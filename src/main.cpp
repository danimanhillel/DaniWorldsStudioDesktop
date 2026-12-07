#include <SDL2/SDL.h>
#include <SDL2/SDL_opengl.h>
#include <SDL2/SDL_syswm.h>
#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_sdl2.h"
#include "imgui_impl_opengl3.h"
#include <vector>
#include <string>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>
#include <map>
#include <deque>
#include <sstream>
#include "effects.h"
#include "overlay_fx.h"
#include "fx_plate.h"
#include "trans_plates.h"
#include "mask_shapes.h"
#include "rife.h"
#include "asr.h"

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libavutil/hwcontext.h>
}
#endif

#ifdef _WIN32
#include <windows.h>
#include <commdlg.h>
#include <objbase.h>
#include <wincodec.h>
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")
#endif

#ifdef _MSC_VER
// MSVC 17.13 access-violates while optimizing this translation unit.
// Later pragmas must not turn optimization back on.
#pragma optimize("", off)
#endif

struct MediaItem {
    std::string path;
    std::string name;
    std::string type;
    float duration = 5.0f;
    float aspect = 16.0f / 9.0f;
    GLuint thumb = 0;
    int thumbW = 0;
    int thumbH = 0;
};

struct VolPoint {
    float norm = 0.0f;
    float gain = 1.0f;
};

struct ClipFx {
    float z1[2][8]{};
    float z2[2][8]{};
    std::vector<float> comb[2][4];
    int combPos[2][4]{};
    std::vector<float> ap[2][2];
    int apPos[2][2]{};
    std::vector<float> delay;
    int delayPos = 0;
    int delayLen = 0;
    double lastEnd = -1.0;
    void clear() {
        memset(z1, 0, sizeof(z1));
        memset(z2, 0, sizeof(z2));
        for (int ch = 0; ch < 2; ch++) {
            for (int k = 0; k < 4; k++) {
                std::fill(comb[ch][k].begin(), comb[ch][k].end(), 0.0f);
                combPos[ch][k] = 0;
            }
            for (int k = 0; k < 2; k++) {
                std::fill(ap[ch][k].begin(), ap[ch][k].end(), 0.0f);
                apPos[ch][k] = 0;
            }
        }
        std::fill(delay.begin(), delay.end(), 0.0f);
        delayPos = 0;
        lastEnd = -1.0;
    }
};

struct ClipMask {
    int kind = 0;
    float x = 0.0f;
    float y = 0.0f;
    float size = 0.55f;
    float aspect = 1.0f;
    float feather = 0.06f;
    float blur = 0.0f;
    float border = 0.0f;
    float borderOp = 1.0f;
};

struct Clip {
    int mediaId = -1;
    float startTime = 0.0f;
    float duration = 5.0f;
    float sourceOffset = 0.0f;
    float speed = 1.0f;
    bool fadeIn = false;
    bool fadeOut = false;
    float opIn = 0.0f;
    float opOut = 0.0f;
    float volIn = 0.0f;
    float volOut = 0.0f;
    bool audioOpen = false;
    int track = 0;
    std::vector<VolPoint> volume;
    bool eqOn = false;
    float eqGain[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    bool reverbOn = false;
    float reverbTime = 1.4f;
    bool delayOn = false;
    float delayTempo = 120.0f;
    std::string fxOut;
    float fxDur = 1.0f;
    float keySim = 0.35f;
    float keySoft = 0.22f;
    float keySpill = 0.80f;
    float gsX = 0.0f;
    float gsY = 0.0f;
    float gsScale = 1.0f;
    float gsAspect = 1.0f;
    float gsRot = 0.0f;
    float gsOpacity = 1.0f;
    int gsFit = 0;
    float gsShade = 0.0f;
    float gsShadeSize = 22.0f;
    bool muted = false;
    float gradeLight = 0.0f;
    float gradeContrast = 0.0f;
    float gradeWarm = 0.0f;
    float gradeTint = 0.0f;
    float gradeSat = 0.0f;
    float gradeShadow = 0.0f;
    float gradeGrain = 0.0f;
    float gradeSharp = 0.0f;
    int anim = -1;
    int animDir = 0;
    float animSpeed = 1.0f;
    int animOut = 1;
    float animZoom = 1.0f;
    float animSpin = 0.0f;
    float animOpacity = 1.0f;
    float animZoom0 = 0.0f;
    int animIn = 1;
    std::vector<OverlayFx> picFx;
    std::vector<ClipMask> masks;
    ClipFx fx;
    bool reverse = false;
    bool ramp = false;
    float rampIn = 1.0f;
    float rampPeak = 4.0f;
    float rampOut = 1.0f;
    float rampAt = 0.50f;
};

static float ClampPlaySpeed(float s) {
    if (s < 0.1f) return 0.1f;
    if (s > 8.0f) return 8.0f;
    return s;
}

static float ClipRate(const Clip& c) {
    return ClampPlaySpeed(c.speed < 0.05f ? 1.0f : c.speed);
}

static void RampKnots(const Clip& c, float& inS, float& peakS, float& outS, float& at) {
    inS = ClampPlaySpeed(c.rampIn);
    peakS = ClampPlaySpeed(c.rampPeak);
    outS = ClampPlaySpeed(c.rampOut);
    at = c.rampAt;
    if (at < 0.08f) at = 0.08f;
    if (at > 0.92f) at = 0.92f;
}

static float RampSpeedAt(const Clip& c, float local) {
    if (!c.ramp) return ClipRate(c);
    float dur = c.duration > 0.001f ? c.duration : 0.001f;
    float u = local / dur;
    if (u < 0.0f) u = 0.0f;
    if (u > 1.0f) u = 1.0f;
    float inS, peakS, outS, at;
    RampKnots(c, inS, peakS, outS, at);
    if (u <= at) return inS + (peakS - inS) * (u / at);
    return peakS + (outS - peakS) * ((u - at) / (1.0f - at));
}

static float RampSpanTo(const Clip& c, float local) {
    float dur = c.duration > 0.0f ? c.duration : 0.0f;
    if (local < 0.0f) local = 0.0f;
    if (local > dur) local = dur;
    if (!c.ramp) return ClipRate(c) * local;
    float inS, peakS, outS, at;
    RampKnots(c, inS, peakS, outS, at);
    float peakT = at * dur;
    if (local <= peakT || peakT < 0.0001f) {
        float denom = std::max(peakT, 0.0001f);
        float s1 = inS + (peakS - inS) * (local / denom);
        return 0.5f * (inS + s1) * local;
    }
    float toPeak = 0.5f * (inS + peakS) * peakT;
    float tail = std::max(0.0001f, dur - peakT);
    float s1 = peakS + (outS - peakS) * ((local - peakT) / tail);
    return toPeak + 0.5f * (peakS + s1) * (local - peakT);
}

static float SourceSpan(const Clip& c) {
    return std::max(0.0f, RampSpanTo(c, c.duration));
}

static float ClipAvgSpeed(const Clip& c) {
    float dur = c.duration > 0.001f ? c.duration : 0.001f;
    float avg = SourceSpan(c) / dur;
    if (avg < 0.1f) avg = 0.1f;
    return ClampPlaySpeed(avg);
}

static float ClipMediaAt(const Clip& c, float local) {
    float walked = RampSpanTo(c, local);
    float src = c.reverse ? (c.sourceOffset + SourceSpan(c) - walked) : (c.sourceOffset + walked);
    if (src < 0.0f) src = 0.0f;
    return src;
}

struct ThumbBlit {
    ImVec2 a;
    ImVec2 b;
    ImVec2 c0;
    ImVec2 c1;
    GLuint tex = 0;
    int w = 0;
    int h = 0;
};

struct BusSegment {
    float start = 0.0f;
    float duration = 5.0f;
    float lightness = 0.0f;
    float contrast = 0.0f;
    float warmth = 0.0f;
    float tint = 0.0f;
    float saturation = 0.0f;
    float shadow = 0.0f;
    float grain = 0.0f;
    float sharpen = 0.0f;
};

struct Subtitle {
    float start = 0.0f;
    float duration = 3.0f;
    std::string text;
};

struct TitleCard {
    float start = 0.0f;
    float duration = 4.0f;
    int kind = 0;
    std::string text;
    std::string sub;
    float x = 0.5f;
    float y = 0.46f;
    float fill[3] = {0.96f, 0.91f, 0.78f};
    float edge[3] = {0.10f, 0.07f, 0.04f};
    float edgeAmt = 0.010f;
    float shade = 0.46f;
    int face = 3;
    int scriptLine = 0;
    float typeScale = 1.0f;
    float rot = 0.0f;
    float shadeThick = 1.0f;
    int anim = -1;
    int animDir = 0;
    float animSpeed = 1.0f;
    int animOut = 1;
    float animZoom = 1.0f;
    float animSpin = 0.0f;
    float animOpacity = 1.0f;
    float animZoom0 = 0.0f;
    int animIn = 1;
};

struct SubStyle {
    float text[3] = {1.0f, 1.0f, 1.0f};
    bool border = true;
    float borderPx = 2.2f;
    float edge[3] = {0.0f, 0.0f, 0.0f};
    bool background = false;
    float bg[3] = {0.0f, 0.0f, 0.0f};
    float bgAlpha = 0.55f;
    float fontScale = 1.0f;
};

const int kGsTrack = 6;
const int kExtraAudio0 = 7;
const int kExtraGs0 = 12;
int gExtraAudio = 0;
int gExtraGs = 0;
int gExtraFx = 0;

static bool IsVideoTrack(int track) { return track >= 0 && track <= 2; }
static bool IsAudioTrack(int track) {
    return (track >= 3 && track <= 5) || (track >= kExtraAudio0 && track < kExtraAudio0 + gExtraAudio);
}
static bool IsGsTrack(int track) {
    return track == kGsTrack || (track >= kExtraGs0 && track < kExtraGs0 + gExtraGs);
}
static int GsSlotOf(int track) {
    if (track == kGsTrack) return 0;
    if (track >= kExtraGs0 && track < kExtraGs0 + gExtraGs) return 1 + (track - kExtraGs0);
    return -1;
}

std::vector<MediaItem> media;
std::vector<Clip> clips;
std::vector<BusSegment> bus;
std::vector<Subtitle> subs;
std::vector<TitleCard> titles;
SubStyle subStyle;
std::vector<ThumbBlit> thumbBlits;
float currentTime = 0.0f;
float pixelsPerSecond = 50.0f;
float masterGain = 1.0f;
float masterRawL = 0.0f;
float masterRawR = 0.0f;
bool isPlaying = false;
bool repeatOn = false;
bool snapEnabled = true;
int selectedClip = -1;
int selectedFx = -1;
std::vector<int> selection;
int fxOther = -1;
float fxProgress = 0.0f;
std::string fxActiveId;
int activeTool = 0;
std::string previewStatus = "Ready";
bool draggingPlayhead = false;
bool previewCinema = false;
bool previewScrub = false;
int cinemaArm = -1;
ImVec4 cinemaRect(0, 0, 0, 0);
ImVec2 cinemaScrub0(0, 0), cinemaScrub1(0, 0);
float cinemaSpan = 8.0f;
int draggingClip = -1;
float dragOffsetX = 0.0f;
ImVec2 previewMin(0, 0), previewMax(0, 0);
ImVec2 previewFrameMin(0, 0), previewFrameMax(0, 0);
ImVec2 previewPanelMin(0, 0), previewPanelMax(0, 0);
bool previewFrameValid = false;
static int bgShow[2] = {-1, -1};
static int bgShowN = 0;
float shownLocal = -1000.0f;
int trimmingClip = -1;
int trimSide = 0;
float trimAnchorX = 0;
float trimOrigStart = 0, trimOrigDur = 0, trimOrigOffset = 0;
int contextClip = -1;
int fxEdit = -1;
bool openClipMenu = false;
int dragVolClip = -1;
int dragVolPt = -1;
int dragVolRole = 0;
int fadeDragClip = -1;
int fadeDragSide = 0;
int fadeDragKind = 0;
float frameDebt = 0.0f;
float timeOriginX = 0.0f;
int exAspect = 0;
static void SplitLongSubs();
int exRes = 1;
int exFpsIdx = 1;
bool exRife = false;
int exSubMode = 0;
int exOutKind = 0;
bool asrOn = false;
int asrPhase = 0;
int asrLang = 0;
int asrChunk = 0;
double asrCursor = 0;
double asrEnd = 0;
std::vector<float> asrPcm;
std::vector<AsrSeg> asrSegs;
std::vector<int> asrList;
int asrListPos = 0;
std::vector<std::pair<int, int>> asrSpans;
int asrSpanPos = 0;
bool asrSpansReady = false;
float asrBase = 0;
float asrSpeed = 1.0f;
int asrOff = 0;
bool requestExport = false;
int mediaMenuIndex = -1;
int mediaArm = -1;
float mediaArmTravel = 0.0f;
bool openMediaMenu = false;
bool mediaPanelOpen = false;
ImVec2 mediaMenuPos(18.0f, 18.0f);
bool audioPanelOpen = false;
bool rampOpen = false;
int rampClip = -1;
ImVec4 rampRect(0, 0, 0, 0);
ImVec4 mediaPanelRect(0, 0, 0, 0);
ImVec4 audioPanelRect(0, 0, 0, 0);
int selectedBus = -1;
int contextBus = -1;
bool openBusMenu = false;
bool busGradeOpen = false;
bool busPanelHoldsMouse = false;
ImVec4 busPanelRect(0, 0, 0, 0);
int selectedSub = -1;
std::vector<int> subSelection;
int marqueeKind = 0;
ImVec2 marqueeStart(0, 0);
bool marqueeLive = false;
bool marqueeMoved = false;
ImVec2 trackLanePos[17];
float tlTrackH = 42.0f;
float tlViewW = 640.0f;
float trackLaneH[17] = {78, 78, 78, 78, 78, 78};
float gsChildH = 78.0f;
static const float kClipBody = 52.0f;
static const float kClipWave = 36.0f;
static const float kClipGap = 2.0f;
struct DragOrig { int idx; float orig; };
std::vector<DragOrig> groupClipDrag;
std::vector<DragOrig> groupSubDrag;
std::vector<int> groupSkip;
float groupAnchor = 0;
int editingSub = -1;
char subEditBuf[512] = {0};
bool subEditorOpen = false;
bool subStyleOpen = false;
int gsPanelClip = -1;
bool gsPanelOpen = false;
int xformClip = -1;
bool xformOpen = false;
int xformDrag = 0;
bool openedPanelThisFrame = false;
bool gsPanelHolds = false;
bool xformHolds = false;
bool subPanelHolds = false;
ImVec4 gsPanelRect(0, 0, 0, 0);
ImVec4 xformRect(0, 0, 0, 0);
ImVec4 subPanelRect(0, 0, 0, 0);
ImVec4 subStyleRect(0, 0, 0, 0);
float gsOriginX = 0.0f;
float gsLaneY = 0.0f;
float gsOriginSlot[6] = {};
float gsLaneYSlot[6] = {};
float gsHSlot[6] = {};
float fxOriginSlot[6] = {};
float fxLaneYSlot[6] = {};
float fxLaneHSlot[6] = {};
float subsOriginX = 0.0f;
float subsLaneY = 0.0f;
int draggingSub = -1;
float subDragOffset = 0.0f;
int trimmingSub = -1;
int trimSubSide = 0;
int selectedTitle = -1;
int draggingTitle = -1;
int trimmingTitle = -1;
int trimTitleSide = 0;
float titleDragOff = 0.0f;
bool titlePosDrag = false;
bool titleEditorOpen = false;
bool titlePanelHolds = false;
bool animOpen = false;
bool animPanelHolds = false;
int animClip = -1;
int animTitle = -1;
float titlesOriginX = 0.0f;
ImVec4 titlePanelRect(0, 0, 0, 0);
ImVec4 animPanelRect(0, 0, 0, 0);
ImVec4 titleHit(0, 0, 0, 0);
float titleHitRot = 0.0f;
ImVec2 titleHitPivot(0, 0);
bool subCoversPointer = false;
char titleBuf[2][256] = {};
int titleBufChars[2] = {};
bool titleArm[2] = {};
int titleEditId = -1;
bool recordFit = false;
bool fitValid = false;
ImVec2 fitA(0, 0), fitB(0, 0);
int gsDrawClip = -1;
ImFont* subtitleFont = nullptr;
ImFont* titleSerif = nullptr;
ImFont* titleBold = nullptr;
ImFont* titleSans = nullptr;
ImFont* titleScript = nullptr;
ImFont* titleSerifHe = nullptr;
ImFont* titleBoldHe = nullptr;
ImFont* titleScriptHe = nullptr;
static const int kFaceCount = 29;
ImFont* titleMore[25] = {};
BusSegment previewGrade;
bool previewGradeOn = false;
int colorClip = -1;
bool colorOpen = false;
bool colorHolds = false;
ImVec4 colorRect(0, 0, 0, 0);
int draggingOv = -1;
int trimmingOv = -1;
int trimOvSide = 0;
float ovDragOffset = 0.0f;
float ovOriginX = 0.0f;
int ovDragMode = 0;
int ovDragIndex = -1;
bool ovPanelOpen = false;
bool clipFxOpen = false;
int clipFxClip = -1;
bool maskOpen = false;
int maskClip = -1;
int maskWhich = 0;
int maskDrag = 0;
ImVec4 maskRect(0, 0, 0, 0);
bool maskHolds = false;
ImVec4 clipFxRect(0, 0, 0, 0);
bool clipFxHolds = false;
int ovPanel = -1;
bool ovPanelHolds = false;
ImVec4 ovPanelRect(0, 0, 0, 0);
int fxHover = -1;
double libClock = 0.0;
std::vector<unsigned char> fontAtlas;
int fontAtlasW = 0;
int fontAtlasH = 0;
bool busHover = false;
float busHoverTime = -1.0f;
float busOriginX = 0.0f;
int draggingBus = -1;
float busDragOffset = 0.0f;
int trimmingBus = -1;
int trimBusSide = 0;
const BusSegment* activeGrade = nullptr;

typedef void (APIENTRY *PFN_glUseProgramProc)(GLuint);
PFN_glUseProgramProc pglUseProgram = nullptr;

static bool PathIsPng(const std::string& path) {
    if (path.size() < 4) return false;
    size_t n = path.size();
    char a = path[n - 3], b = path[n - 2], c = path[n - 1];
    if (path[n - 4] != '.') return false;
    if (a == 'P') a = 'p';
    if (b == 'N') b = 'n';
    if (c == 'G') c = 'g';
    return a == 'p' && b == 'n' && c == 'g';
}

#ifdef HAVE_FFMPEG
struct AudioSrc {
    int mediaId = -1;
    AVFormatContext* fmt = nullptr;
    AVCodecContext* codec = nullptr;
    SwrContext* swr = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* packet = nullptr;
    int stream = -1;
    bool failed = false;
    bool noAudio = false;
    bool atEnd = false;
    double nextTime = -1;
    std::vector<int16_t> fifo;
};

std::vector<AudioSrc> audioSrcs;
SDL_AudioDeviceID audioDev = 0;

struct HwDec {
    AVBufferRef* device = nullptr;
    AVFrame* sw = nullptr;
    AVPixelFormat pix = AV_PIX_FMT_NONE;
    const char* name = "CPU";
    bool on = false;
    void Free() {
        if (sw) av_frame_free(&sw);
        if (device) av_buffer_unref(&device);
        pix = AV_PIX_FMT_NONE;
        name = "CPU";
        on = false;
    }
};

static AVPixelFormat HwGetFormat(AVCodecContext* ctx, const AVPixelFormat* fmts) {
    AVPixelFormat want = (ctx && ctx->opaque) ? ((HwDec*)ctx->opaque)->pix : AV_PIX_FMT_NONE;
    if (want != AV_PIX_FMT_NONE) {
        for (const AVPixelFormat* p = fmts; *p != AV_PIX_FMT_NONE; ++p)
            if (*p == want) return *p;
    }
    return fmts[0];
}

static bool AttachHw(AVCodecContext* ctx, const AVCodec* codec, HwDec& hw) {
    const AVHWDeviceType types[2] = { AV_HWDEVICE_TYPE_CUDA, AV_HWDEVICE_TYPE_D3D11VA };
    const char* names[2] = { "NVDEC", "D3D11" };
    for (int t = 0; t < 2; t++) {
        AVPixelFormat pix = AV_PIX_FMT_NONE;
        bool found = false;
        for (int i = 0;; i++) {
            const AVCodecHWConfig* cfg = avcodec_get_hw_config(codec, i);
            if (!cfg) break;
            if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && cfg->device_type == types[t]) {
                found = true;
                pix = cfg->pix_fmt;
                break;
            }
        }
        if (!found) continue;
        AVBufferRef* dev = nullptr;
        if (av_hwdevice_ctx_create(&dev, types[t], nullptr, nullptr, 0) < 0) continue;
        hw.Free();
        hw.device = dev;
        hw.pix = pix;
        hw.name = names[t];
        hw.on = true;
        ctx->hw_device_ctx = av_buffer_ref(dev);
        ctx->opaque = &hw;
        ctx->get_format = HwGetFormat;
        ctx->thread_count = 1;
        return true;
    }
    return false;
}

static bool OpenDecoder(AVCodecContext*& ctx, const AVCodec* codec, const AVCodecParameters* par, HwDec*& hw, const char*& how, bool allowHw = true) {
    how = "CPU";
    if (!codec || !par) return false;
    for (int attempt = allowHw ? 0 : 1; attempt < 2; attempt++) {
        if (ctx) avcodec_free_context(&ctx);
        ctx = avcodec_alloc_context3(codec);
        if (!ctx) return false;
        if (avcodec_parameters_to_context(ctx, par) < 0) {
            avcodec_free_context(&ctx);
            return false;
        }
        if (attempt == 0) {
            if (!hw) hw = new HwDec();
            else hw->Free();
            if (!AttachHw(ctx, codec, *hw)) continue;
        } else if (hw) {
            hw->Free();
        }
        if (avcodec_open2(ctx, codec, nullptr) >= 0) {
            if (attempt == 0 && hw && hw->on && ctx->pix_fmt == hw->pix) how = hw->name;
            else how = "CPU";
            return true;
        }
    }
    if (ctx) avcodec_free_context(&ctx);
    if (hw) hw->Free();
    return false;
}

static AVFrame* DownloadFrame(HwDec* hw, AVFrame* frame) {
    if (!frame) return nullptr;
    if (!hw || !hw->on || frame->format != hw->pix) return frame;
    if (!hw->sw) hw->sw = av_frame_alloc();
    if (!hw->sw) return nullptr;
    av_frame_unref(hw->sw);
    if (av_hwframe_transfer_data(hw->sw, frame, 0) < 0) return nullptr;
    hw->sw->best_effort_timestamp = frame->best_effort_timestamp;
    return hw->sw;
}

void BuildSolidPixels(int kind, std::vector<uint8_t>& px, int W, int H);
int SolidKindFromPath(const std::string& path);
bool IsSolidPath(const std::string& path);
bool SolidHasAlpha(const std::string& path);
void EnsureSolidThumbs();
static GLuint gSolidTex[4] = {0, 0, 0, 0};

static void OpaqueIfNoAlpha(uint8_t* rgba, int w, int h, int stride, AVPixelFormat srcFmt) {
    if (!rgba || w < 1 || h < 1 || stride < 4) return;
    const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(srcFmt);
    if (desc && (desc->flags & AV_PIX_FMT_FLAG_ALPHA)) return;
    for (int y = 0; y < h; y++) {
        uint8_t* row = rgba + (size_t)y * (size_t)stride;
        for (int x = 0; x < w; x++) row[x * 4 + 3] = 255;
    }
}

static void KeepSwsAlpha(SwsContext* sws) {
    if (!sws) return;
    const int* coef = sws_getCoefficients(SWS_CS_DEFAULT);
    sws_setColorspaceDetails(sws, coef, 1, coef, 1, 0, 1 << 16, 1 << 16);
}

class VideoPlayer {
public:
    AVFormatContext* fmtCtx = nullptr;
    AVCodecContext* codecCtx = nullptr;
    SwsContext* swsCtx = nullptr;
    AVFrame* frame = nullptr;
    AVFrame* rgbFrame = nullptr;
    uint8_t* rgbBuffer = nullptr;
    HwDec* hw = nullptr;
    int videoStream = -1;
    int width = 0, height = 0;
    int srcW = 0, srcH = 0;
    GLuint texture = 0;
    bool hasFrame = false;
    bool still = false;
    bool keepAlpha = false;
    double lastPts = -1;
    AVPixelFormat swsFmt = AV_PIX_FMT_NONE;
    const char* decName = "CPU";
    std::string lastError;

    ~VideoPlayer() { Close(); }

    bool Open(const std::string& path) {
        Close();
        keepAlpha = PathIsPng(path);
        if (path.rfind("solid:", 0) == 0) {
            int kind = 0;
            if (path == "solid:bars") kind = 1;
            else if (path == "solid:green") kind = 2;
            else if (path == "solid:sides") kind = 3;
            std::vector<uint8_t> px;
            BuildSolidPixels(kind, px, 640, 360);
            still = true;
            decName = "Solid";
            lastPts = 0;
            lastError.clear();
            return ShowRGBA(px.data(), 640, 360);
        }
        if (avformat_open_input(&fmtCtx, path.c_str(), nullptr, nullptr) < 0) {
            lastError = "Cannot open file"; return false;
        }
        if (avformat_find_stream_info(fmtCtx, nullptr) < 0) {
            lastError = "No stream info"; return false;
        }
        videoStream = -1;
        for (unsigned i = 0; i < fmtCtx->nb_streams; i++) {
            if (fmtCtx->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) {
                videoStream = (int)i; break;
            }
        }
        if (videoStream < 0) { lastError = "No video stream"; return false; }
        const AVCodec* codec = avcodec_find_decoder(fmtCtx->streams[videoStream]->codecpar->codec_id);
        if (!codec) { lastError = "No decoder"; return false; }
        const char* openedAs = "CPU";
        if (!OpenDecoder(codecCtx, codec, fmtCtx->streams[videoStream]->codecpar, hw, openedAs)) {
            lastError = "Cannot open codec"; return false;
        }
        decName = openedAs;
        frame = av_frame_alloc();
        rgbFrame = av_frame_alloc();
        lastError.clear();
        return true;
    }

    bool EnsureTextureFrom(AVFrame* src) {
        if (!src || src->width <= 0 || src->height <= 0) return false;
        AVPixelFormat srcFmt = (AVPixelFormat)src->format;
        int dw = src->width;
        int dh = src->height;
        int edge = std::max(dw, dh);
        if (edge > 960) {
            double s = 960.0 / (double)edge;
            dw = std::max(2, (int)std::lround(src->width * s) & ~1);
            dh = std::max(2, (int)std::lround(src->height * s) & ~1);
        }
        if (texture && swsCtx && width == dw && height == dh && swsFmt == srcFmt && srcW == src->width && srcH == src->height) return true;
        if (swsCtx) { sws_freeContext(swsCtx); swsCtx = nullptr; }
        if (rgbBuffer) { av_free(rgbBuffer); rgbBuffer = nullptr; }
        if (!rgbFrame) rgbFrame = av_frame_alloc();
        srcW = src->width;
        srcH = src->height;
        width = dw;
        height = dh;
        swsFmt = srcFmt;
        int numBytes = av_image_get_buffer_size(AV_PIX_FMT_RGBA, width, height, 1);
        rgbBuffer = (uint8_t*)av_malloc(numBytes);
        av_image_fill_arrays(rgbFrame->data, rgbFrame->linesize, rgbBuffer, AV_PIX_FMT_RGBA, width, height, 1);
        swsCtx = sws_getContext(srcW, srcH, srcFmt, width, height, AV_PIX_FMT_RGBA,
                                SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        if (!swsCtx) { lastError = "sws failed"; return false; }
        if (keepAlpha) KeepSwsAlpha(swsCtx);
        if (!texture) glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        return true;
    }

    bool ShowRGBA(const uint8_t* rgba, int w, int h) {
        if (!rgba || w < 2 || h < 2) return false;
        if (!texture) glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        if (width != w || height != h || !hasFrame) {
            width = w;
            height = h;
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        }
        hasFrame = true;
        return true;
    }

    void Seek(float seconds) {
        if (still) { lastPts = 0; return; }
        if (!fmtCtx || videoStream < 0 || !codecCtx) return;
        int64_t ts = (int64_t)(seconds / av_q2d(fmtCtx->streams[videoStream]->time_base));
        av_seek_frame(fmtCtx, videoStream, ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(codecCtx);
        lastPts = -1;
    }

    bool GrabFrame() {
        if (still) { lastPts = 0; return hasFrame; }
        if (!fmtCtx || !codecCtx) return false;
        AVPacket* packet = av_packet_alloc();
        int reads = 0;
        while (reads < 64 && av_read_frame(fmtCtx, packet) >= 0) {
            reads++;
            if (packet->stream_index == videoStream) {
                int send = avcodec_send_packet(codecCtx, packet);
                if (send == 0 || send == AVERROR(EAGAIN)) {
                    if (avcodec_receive_frame(codecCtx, frame) == 0) {
                        if (frame->best_effort_timestamp != AV_NOPTS_VALUE && fmtCtx && videoStream >= 0)
                            lastPts = frame->best_effort_timestamp * av_q2d(fmtCtx->streams[videoStream]->time_base);
                        else {
                            double step = 1.0 / 30.0;
                            if (codecCtx->framerate.num > 0 && codecCtx->framerate.den > 0)
                                step = (double)codecCtx->framerate.den / (double)codecCtx->framerate.num;
                            lastPts = (lastPts < 0.0 ? 0.0 : lastPts) + step;
                        }
                        AVFrame* src = DownloadFrame(hw, frame);
                        if (!src) { av_packet_free(&packet); return false; }
                        if (!EnsureTextureFrom(src)) { av_packet_free(&packet); return false; }
                        sws_scale(swsCtx, src->data, src->linesize, 0, srcH, rgbFrame->data, rgbFrame->linesize);
                        if (!keepAlpha) OpaqueIfNoAlpha(rgbFrame->data[0], width, height, rgbFrame->linesize[0], (AVPixelFormat)src->format);
                        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                        glBindTexture(GL_TEXTURE_2D, texture);
                        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgbFrame->data[0]);
                        hasFrame = true;
                        av_packet_free(&packet);
                        return true;
                    }
                }
            }
            av_packet_unref(packet);
        }
        avcodec_send_packet(codecCtx, nullptr);
        if (avcodec_receive_frame(codecCtx, frame) == 0) {
            if (frame->best_effort_timestamp != AV_NOPTS_VALUE && fmtCtx && videoStream >= 0)
                lastPts = frame->best_effort_timestamp * av_q2d(fmtCtx->streams[videoStream]->time_base);
            else lastPts = (lastPts < 0.0 ? 0.0 : lastPts);
            AVFrame* src = DownloadFrame(hw, frame);
            if (src && EnsureTextureFrom(src)) {
                sws_scale(swsCtx, src->data, src->linesize, 0, srcH, rgbFrame->data, rgbFrame->linesize);
                if (!keepAlpha) OpaqueIfNoAlpha(rgbFrame->data[0], width, height, rgbFrame->linesize[0], (AVPixelFormat)src->format);
                glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
                glBindTexture(GL_TEXTURE_2D, texture);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, rgbFrame->data[0]);
                hasFrame = true;
                av_packet_free(&packet);
                return true;
            }
        }
        av_packet_free(&packet);
        return false;
    }

    void Close() {
        if (texture) { glDeleteTextures(1, &texture); texture = 0; }
        if (swsCtx) { sws_freeContext(swsCtx); swsCtx = nullptr; }
        if (rgbBuffer) { av_free(rgbBuffer); rgbBuffer = nullptr; }
        if (rgbFrame) { av_frame_free(&rgbFrame); }
        if (frame) { av_frame_free(&frame); }
        if (codecCtx) { avcodec_free_context(&codecCtx); }
        if (hw) { hw->Free(); delete hw; hw = nullptr; }
        if (fmtCtx) { avformat_close_input(&fmtCtx); }
        hasFrame = false;
        width = 0;
        height = 0;
        srcW = 0;
        srcH = 0;
        lastPts = -1;
        swsFmt = AV_PIX_FMT_NONE;
        decName = "CPU";
        still = false;
    }
};

struct PreviewRam {
    struct Frame { float pts = 0; std::vector<uint8_t> rgba; };
    struct Slot { int w = 0; int h = 0; uint64_t bytes = 0; std::vector<Frame> frames; };
    struct Span { float a = 0; float b = 0; };
    struct Task {
        int gen = 0;
        int media = -1;
        std::string path;
        float from = 0;
        float to = 0;
        bool image = false;
        int protect = -1;
        bool side = false;
    };

    std::mutex mu;
    std::condition_variable cv;
    std::map<int, Slot> slots;
    std::map<int, std::vector<Span>> done;
    std::thread worker;
    std::thread aheadWorker;
    std::condition_variable aheadCv;
    std::atomic<bool> stop{false};
    std::atomic<bool> pause{false};
    std::atomic<bool> stalled{false};
    std::atomic<int> gen{1};
    std::atomic<int> aheadGen{1};
    std::atomic<int> pct{0};
    std::atomic<int> decoding{-1};
    std::atomic<uint64_t> usedBytes{0};
    float activeFrom = 0;
    float activeTo = 0;
    Task pending;
    bool hasTask = false;
    bool busy = false;
    Task aheadPending;
    bool hasAhead = false;
    bool aheadBusy = false;
    int aheadMedia = -1;
    float aheadFrom = 0;
    float aheadTo = 0;
    struct Live {
        AVFormatContext* fmt = nullptr;
        AVCodecContext* ctx = nullptr;
        HwDec* hw = nullptr;
        AVFrame* frame = nullptr;
        AVPacket* pkt = nullptr;
        SwsContext* sws = nullptr;
        int stream = -1;
        int media = -1;
        int dw = 0;
        int dh = 0;
        float lastPts = -1;
        std::string path;
        std::vector<uint8_t> rgba;
        void Close() {
            if (sws) sws_freeContext(sws);
            sws = nullptr;
            if (pkt) av_packet_free(&pkt);
            if (frame) av_frame_free(&frame);
            if (ctx) avcodec_free_context(&ctx);
            if (hw) { hw->Free(); delete hw; hw = nullptr; }
            if (fmt) avformat_close_input(&fmt);
            stream = -1;
            media = -1;
            dw = 0;
            dh = 0;
            lastPts = -1;
            path.clear();
            rgba.clear();
        }
    };
    Live live;
    Live aheadLive;

    bool Current(const Task& task) const {
        return task.gen == (task.side ? aheadGen.load() : gen.load());
    }

    ~PreviewRam() { Stop(); }

    static bool RoomFor(size_t bytes) {
        uint64_t room = 512ull << 20;
#ifdef _WIN32
        MEMORYSTATUSEX mem;
        mem.dwLength = sizeof(mem);
        if (GlobalMemoryStatusEx(&mem)) {
            uint64_t reserve = mem.ullTotalPhys / 5;
            if (reserve < (2ull << 30)) reserve = 2ull << 30;
            room = mem.ullAvailPhys > reserve ? mem.ullAvailPhys - reserve : 0;
        }
#endif
        return room >= bytes;
    }

    bool MakeRoom(int keep, size_t need, int protect = -1) {
        const uint64_t cap = 1024ull << 20;
        auto tooBig = [&]() {
            return usedBytes.load() + (uint64_t)need > cap || !RoomFor(need);
        };
        if (!tooBig()) return true;
        std::lock_guard<std::mutex> lk(mu);
        while (usedBytes.load() + (uint64_t)need > cap || !RoomFor(need)) {
            int victim = -1;
            uint64_t biggest = 0;
            for (auto& kv : slots) {
                if (kv.first == keep || kv.first == protect) continue;
                if (kv.second.bytes > biggest) { biggest = kv.second.bytes; victim = kv.first; }
            }
            if (victim < 0) return false;
            uint64_t n = slots[victim].bytes;
            uint64_t cur = usedBytes.load();
            usedBytes = cur > n ? cur - n : 0;
            slots.erase(victim);
            done.erase(victim);
        }
        return true;
    }

    void Push(int media, float pts, int w, int h, std::vector<uint8_t>& rgba, const Task& task) {
        std::lock_guard<std::mutex> lk(mu);
        if (!Current(task)) return;
        Slot& s = slots[media];
        if ((s.w && s.w != w) || (s.h && s.h != h)) {
            usedBytes -= s.bytes;
            s.frames.clear();
            s.bytes = 0;
            done.erase(media);
        }
        s.w = w;
        s.h = h;
        auto it = s.frames.begin();
        while (it != s.frames.end() && it->pts + 0.001f < pts) ++it;
        if (it != s.frames.end() && std::fabs(it->pts - pts) < 0.012f) return;
        size_t n = rgba.size();
        s.frames.insert(it, Frame{pts, std::move(rgba)});
        s.bytes += n;
        usedBytes += n;
    }

    void MarkDone(int media, float a, float b) {
        std::lock_guard<std::mutex> lk(mu);
        done[media].push_back(Span{a, b});
    }

    bool Covered(int media, float a, float b) {
        std::lock_guard<std::mutex> lk(mu);
        auto it = done.find(media);
        if (it == done.end()) return false;
        for (const Span& s : it->second)
            if (s.a <= a + 0.08f && s.b + 0.08f >= b) return true;
        return false;
    }

    void Decode(const Task& task, Live& dec) {
        bool reuse = dec.fmt && dec.ctx && dec.frame && dec.pkt && dec.media == task.media && dec.path == task.path && dec.stream >= 0;
        if (reuse && !task.image && task.to <= dec.lastPts + 0.04f) {
            if (Has(task.media, task.to)) {
                MarkDone(task.media, task.from, task.to);
                return;
            }
            reuse = false;
        }
        if (reuse && !task.image && task.from > dec.lastPts + 0.75f) reuse = false;
        float resume = dec.lastPts;
        if (!reuse) {
            dec.Close();
            if (avformat_open_input(&dec.fmt, task.path.c_str(), nullptr, nullptr) < 0 ||
                avformat_find_stream_info(dec.fmt, nullptr) < 0) {
                dec.Close();
                MarkDone(task.media, task.from, task.to);
                return;
            }
            int stream = -1;
            for (unsigned i = 0; i < dec.fmt->nb_streams; i++) {
                if (dec.fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { stream = (int)i; break; }
            }
            const AVCodec* codec = stream >= 0 ? avcodec_find_decoder(dec.fmt->streams[stream]->codecpar->codec_id) : nullptr;
            const char* how = "CPU";
            if (stream < 0 || !codec || !OpenDecoder(dec.ctx, codec, dec.fmt->streams[stream]->codecpar, dec.hw, how, !task.side)) {
                dec.Close();
                MarkDone(task.media, task.from, task.to);
                return;
            }
            dec.frame = av_frame_alloc();
            dec.pkt = av_packet_alloc();
            if (!dec.frame || !dec.pkt) { dec.Close(); return; }
            dec.stream = stream;
            dec.media = task.media;
            dec.path = task.path;
            resume = task.from;
            {
                std::lock_guard<std::mutex> lk(mu);
                auto it = slots.find(task.media);
                if (it != slots.end()) {
                    float lowest = 1.0e9f;
                    bool any = false;
                    for (const Frame& f : it->second.frames) {
                        if (f.pts < task.from - 0.02f || f.pts >= task.to) continue;
                        any = true;
                        if (f.pts < lowest) lowest = f.pts;
                        if (f.pts > resume) resume = f.pts;
                    }
                    if (any && lowest > task.from + 0.20f) resume = task.from;
                }
            }
            if (!task.image && resume > 0.02f) {
                int64_t ts = (int64_t)(resume / av_q2d(dec.fmt->streams[stream]->time_base));
                av_seek_frame(dec.fmt, stream, ts, AVSEEK_FLAG_BACKWARD);
                avcodec_flush_buffers(dec.ctx);
            }
            dec.lastPts = -1;
        }
        bool eof = false;
        int spins = 0;
        while (!stop.load() && !pause.load() && Current(task) && spins < 200000) {
            spins++;
            if (av_read_frame(dec.fmt, dec.pkt) < 0) { eof = true; break; }
            if (dec.pkt->stream_index != dec.stream) { av_packet_unref(dec.pkt); continue; }
            int send = avcodec_send_packet(dec.ctx, dec.pkt);
            av_packet_unref(dec.pkt);
            if (send < 0 && send != AVERROR(EAGAIN)) continue;
            while (avcodec_receive_frame(dec.ctx, dec.frame) == 0) {
                if (stop.load() || pause.load() || !Current(task)) return;
                AVFrame* src = DownloadFrame(dec.hw, dec.frame);
                if (!src || src->width <= 0 || src->height <= 0) continue;
                if (!dec.sws) {
                    int edge = std::max(src->width, src->height);
                    dec.dw = src->width;
                    dec.dh = src->height;
                    if (edge > 960) {
                        double s = 960.0 / (double)edge;
                        dec.dw = std::max(2, (int)std::lround(src->width * s) & ~1);
                        dec.dh = std::max(2, (int)std::lround(src->height * s) & ~1);
                    }
                    dec.sws = sws_getContext(src->width, src->height, (AVPixelFormat)src->format, dec.dw, dec.dh, AV_PIX_FMT_RGBA,
                                             SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
                    if (dec.sws && task.media >= 0 && task.media < (int)media.size() && PathIsPng(media[task.media].path))
                        KeepSwsAlpha(dec.sws);
                    dec.rgba.assign((size_t)dec.dw * (size_t)dec.dh * 4, 0);
                }
                if (!dec.sws || dec.rgba.empty()) return;
                uint8_t* dstData[1] = { dec.rgba.data() };
                int dstLines[1] = { dec.dw * 4 };
                sws_scale(dec.sws, src->data, src->linesize, 0, src->height, dstData, dstLines);
                bool png = task.media >= 0 && task.media < (int)media.size() && PathIsPng(media[task.media].path);
                if (!png) OpaqueIfNoAlpha(dec.rgba.data(), dec.dw, dec.dh, dec.dw * 4, (AVPixelFormat)src->format);
                float pts = 0;
                if (!task.image && dec.frame->best_effort_timestamp != AV_NOPTS_VALUE)
                    pts = (float)(dec.frame->best_effort_timestamp * av_q2d(dec.fmt->streams[dec.stream]->time_base));
                else if (!task.image)
                    pts = dec.lastPts < 0 ? resume : dec.lastPts + 0.033f;
                if (!task.image && pts + 0.04f < resume) continue;
                if (!task.image && pts > task.to + 0.06f) {
                    MarkDone(task.media, task.from, task.to);
                    return;
                }
                if (!MakeRoom(task.media, dec.rgba.size(), task.protect)) { stalled = true; return; }
                stalled = false;
                std::vector<uint8_t> owned = dec.rgba;
                Push(task.media, pts, dec.dw, dec.dh, owned, task);
                dec.lastPts = pts;
                if (task.image) {
                    MarkDone(task.media, task.from, task.to);
                    dec.Close();
                    return;
                }
            }
        }
        if (eof && Current(task) && !pause.load()) {
            MarkDone(task.media, task.from, task.to);
            dec.Close();
        }
    }

    void ThreadMain() {
#ifdef _WIN32
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
        while (!stop.load()) {
            Task task;
            {
                std::unique_lock<std::mutex> lk(mu);
                cv.wait(lk, [&]{ return stop.load() || hasTask; });
                if (stop.load()) break;
                task = pending;
                hasTask = false;
                busy = true;
                activeFrom = task.from;
                activeTo = task.to;
                decoding.store(task.media);
            }
            if (!pause.load() && task.gen == gen.load()) Decode(task, live);
            decoding.store(-1);
            std::lock_guard<std::mutex> lk(mu);
            busy = false;
        }
        live.Close();
#ifdef _WIN32
        CoUninitialize();
#endif
    }

    void AheadMain() {
#ifdef _WIN32
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
        while (!stop.load()) {
            Task task;
            {
                std::unique_lock<std::mutex> lk(mu);
                aheadCv.wait(lk, [&]{ return stop.load() || hasAhead; });
                if (stop.load()) break;
                task = aheadPending;
                hasAhead = false;
                aheadBusy = true;
                aheadMedia = task.media;
                aheadFrom = task.from;
                aheadTo = task.to;
            }
            if (!pause.load() && Current(task)) Decode(task, aheadLive);
            std::lock_guard<std::mutex> lk(mu);
            aheadBusy = false;
            aheadMedia = -1;
        }
        aheadLive.Close();
#ifdef _WIN32
        CoUninitialize();
#endif
    }

    void EnsureThread() {
        if (worker.joinable()) return;
        stop = false;
        worker = std::thread([this]{ ThreadMain(); });
    }

    void EnsureAhead() {
        if (aheadWorker.joinable()) return;
        aheadWorker = std::thread([this]{ AheadMain(); });
    }

    void SetPaused(bool v) { pause.store(v); if (!v) { cv.notify_all(); aheadCv.notify_all(); } }

    void Clear() {
        gen.fetch_add(1);
        aheadGen.fetch_add(1);
        std::lock_guard<std::mutex> lk(mu);
        slots.clear();
        done.clear();
        usedBytes = 0;
        hasTask = false;
        hasAhead = false;
        pct = 0;
        stalled = false;
    }

    void Forget(int id) {
        gen.fetch_add(1);
        aheadGen.fetch_add(1);
        std::lock_guard<std::mutex> lk(mu);
        auto it = slots.find(id);
        if (it != slots.end()) {
            uint64_t n = it->second.bytes;
            uint64_t cur = usedBytes.load();
            usedBytes = cur > n ? cur - n : 0;
            std::vector<Frame>().swap(it->second.frames);
            slots.erase(it);
        }
        std::map<int, Slot> shifted;
        for (auto& kv : slots) {
            int k = kv.first > id ? kv.first - 1 : kv.first;
            shifted.emplace(k, std::move(kv.second));
        }
        slots.swap(shifted);
        std::map<int, std::vector<Span>> kept;
        for (auto& kv : done) {
            if (kv.first == id) continue;
            int k = kv.first > id ? kv.first - 1 : kv.first;
            kept.emplace(k, std::move(kv.second));
        }
        done.swap(kept);
        if (hasTask) {
            if (pending.media == id) hasTask = false;
            else if (pending.media > id) pending.media--;
        }
        if (hasAhead) {
            if (aheadPending.media == id) hasAhead = false;
            else if (aheadPending.media > id) aheadPending.media--;
        }
        stalled = false;
        uint64_t sum = 0;
        for (auto& kv : slots) {
            kv.second.bytes = 0;
            for (const Frame& f : kv.second.frames) kv.second.bytes += f.rgba.size();
            sum += kv.second.bytes;
        }
        usedBytes = sum;
    }

    void Stop() {
        stop = true;
        gen.fetch_add(1);
        aheadGen.fetch_add(1);
        cv.notify_all();
        aheadCv.notify_all();
        if (worker.joinable()) worker.join();
        if (aheadWorker.joinable()) aheadWorker.join();
    }

    bool Present(VideoPlayer* p, int media, float mediaT) {
        if (!p || media < 0) return false;
        std::vector<uint8_t> copy;
        int w = 0, h = 0;
        float pts = 0;
        {
            std::lock_guard<std::mutex> lk(mu);
            auto it = slots.find(media);
            if (it == slots.end() || it->second.frames.empty()) return false;
            const Slot& s = it->second;
            int best = 0;
            if (s.frames.size() > 1) {
                int lo = 0, hi = (int)s.frames.size() - 1, ans = 0;
                while (lo <= hi) {
                    int mid = (lo + hi) / 2;
                    if (s.frames[mid].pts <= mediaT + 0.02f) { ans = mid; lo = mid + 1; }
                    else hi = mid - 1;
                }
                best = ans;
            }
            if (std::fabs(s.frames[best].pts - mediaT) > 0.20f) return false;
            copy = s.frames[best].rgba;
            w = s.w;
            h = s.h;
            pts = s.frames[best].pts;
        }
        if (!p->ShowRGBA(copy.data(), w, h)) return false;
        p->lastPts = pts;
        return true;
    }

    bool Has(int media, float mediaT) {
        if (media < 0) return false;
        std::lock_guard<std::mutex> lk(mu);
        auto it = slots.find(media);
        if (it == slots.end() || it->second.frames.empty()) return false;
        const Slot& s = it->second;
        int best = 0;
        if (s.frames.size() > 1) {
            int lo = 0, hi = (int)s.frames.size() - 1, ans = 0;
            while (lo <= hi) {
                int midI = (lo + hi) / 2;
                if (s.frames[midI].pts <= mediaT + 0.02f) { ans = midI; lo = midI + 1; }
                else hi = midI - 1;
            }
            best = ans;
        }
        return std::fabs(s.frames[best].pts - mediaT) <= 0.20f;
    }

    bool BusyOn(int media) {
        if (media < 0) return false;
        if (decoding.load() == media) return true;
        std::lock_guard<std::mutex> lk(mu);
        if ((busy || hasTask) && pending.media == media) return true;
        if (aheadMedia == media) return true;
        if (hasAhead && aheadPending.media == media) return true;
        return false;
    }

    bool BusyNear(int media, float t) {
        if (media < 0) return false;
        std::lock_guard<std::mutex> lk(mu);
        if (decoding.load() == media && t >= activeFrom - 0.25f && t <= activeTo + 0.25f) return true;
        if ((busy || hasTask) && pending.media == media && t >= pending.from - 0.25f && t <= pending.to + 0.25f) return true;
        if (aheadBusy && aheadMedia == media && t >= aheadFrom - 0.25f && t <= aheadTo + 0.25f) return true;
        if (hasAhead && aheadPending.media == media && t >= aheadPending.from - 0.25f && t <= aheadPending.to + 0.25f) return true;
        return false;
    }

    int Percent() const { return pct.load(); }
    bool MemoryFull() const { return stalled.load() && pct.load() < 99; }

    void Tick(float time) {
        struct R { int media; std::string path; float a, b, rank; bool image; };
        std::vector<R> ranges;
        const float nearBehind = 2.0f;
        const float nearAhead = 20.0f;
        const uint64_t fullBudget = 200ull << 20;
        auto proxyBytes = [](float aspect) -> int {
            if (!(aspect > 0.05f)) aspect = 16.0f / 9.0f;
            int w, h;
            if (aspect >= 1.0f) {
                w = 960;
                h = std::max(2, ((int)std::lround(960.0 / aspect)) & ~1);
            } else {
                h = 960;
                w = std::max(2, ((int)std::lround(960.0 * aspect)) & ~1);
            }
            return w * h * 4;
        };
        int frontClip = -1;
        int frontTrack = 99;
        for (int i = 0; i < (int)clips.size(); i++) {
            const Clip& c = clips[i];
            if (c.track >= 3) continue;
            if (time < c.startTime || time >= c.startTime + c.duration) continue;
            if (c.track < frontTrack) { frontTrack = c.track; frontClip = i; }
        }
        for (int i = 0; i < (int)clips.size(); i++) {
            const Clip& c = clips[i];
            if (c.track >= 3) continue;
            if (c.mediaId < 0 || c.mediaId >= (int)media.size()) continue;
            if (media[c.mediaId].type == "audio") continue;
            if (IsSolidPath(media[c.mediaId].path)) continue;
            float clipEnd = c.startTime + c.duration;
            bool image = media[c.mediaId].type == "image";
            float speed = RampSpeedAt(c, std::max(0.0f, time - c.startTime));
            float srcA = std::max(0.0f, c.sourceOffset);
            float srcB = c.sourceOffset + (image ? 0.05f : SourceSpan(c));
            if (!image && media[c.mediaId].duration > 0.2f && srcB > media[c.mediaId].duration + 0.05f)
                srcB = media[c.mediaId].duration + 0.05f;
            if (srcB < srcA + 0.04f) srcB = srcA + 0.04f;
            uint64_t est = (uint64_t)(std::max(0.04f, srcB - srcA) * 30.0 * proxyBytes(media[c.mediaId].aspect));
            bool full = image || est <= fullBudget;
            if (full) {
                if (clipEnd < time - nearBehind || c.startTime > time + nearAhead) continue;
            } else if (clipEnd < time - 1.0f || c.startTime > time + 8.0f) {
                continue;
            }
            R r;
            r.media = c.mediaId;
            r.path = media[c.mediaId].path;
            r.image = image;
            bool upcoming = time + 0.02f < c.startTime;
            if (full) {
                r.a = image ? 0.0f : srcA;
                r.b = image ? 0.05f : srcB;
            } else if (upcoming) {
                float visB = std::min(clipEnd, c.startTime + 5.0f);
                float a = ClipMediaAt(c, 0.0f);
                float b = ClipMediaAt(c, visB - c.startTime);
                r.a = std::min(a, b);
                r.b = std::max(a, b);
                if (r.b > r.a + 5.0f) {
                    if (c.reverse) r.a = r.b - 5.0f;
                    else r.b = r.a + 5.0f;
                }
                if (media[c.mediaId].duration > 0.2f && r.b > media[c.mediaId].duration + 0.05f)
                    r.b = media[c.mediaId].duration + 0.05f;
                if (r.a > r.b - 0.04f) r.a = std::max(0.0f, r.b - 0.04f);
                if (r.b < r.a + 0.04f) r.b = r.a + 0.04f;
            } else {
                float visA = std::max(c.startTime, time - (c.reverse ? 0.3f : 1.0f));
                float aheadSec = c.reverse ? std::min(3.0f, 0.9f / speed) : 7.0f;
                float visB = std::min(clipEnd, time + aheadSec);
                float a = ClipMediaAt(c, visA - c.startTime);
                float b = ClipMediaAt(c, visB - c.startTime);
                r.a = std::min(a, b);
                r.b = std::max(a, b);
                if (r.b > r.a + 8.0f) {
                    if (c.reverse) r.a = r.b - 8.0f;
                    else r.b = r.a + 8.0f;
                }
                if (media[c.mediaId].duration > 0.2f && r.b > media[c.mediaId].duration + 0.05f)
                    r.b = media[c.mediaId].duration + 0.05f;
                if (r.a > r.b - 0.04f) r.a = std::max(0.0f, r.b - 0.04f);
                if (r.b < r.a + 0.04f) r.b = r.a + 0.04f;
            }
            if (upcoming) {
                float lead = c.startTime - time;
                r.rank = lead <= 8.0f ? -0.5f + lead * 0.01f : lead;
            } else if (time > clipEnd) r.rank = time - clipEnd;
            else r.rank = (i == frontClip) ? -1.0f : 0.0f;
            ranges.push_back(r);
        }
        std::sort(ranges.begin(), ranges.end(), [](const R& a, const R& b) {
            if (a.media != b.media) return a.media < b.media;
            return a.a < b.a;
        });
        std::vector<R> merged;
        for (const R& r : ranges) {
            if (!merged.empty() && merged.back().media == r.media && r.a <= merged.back().b + 0.20f
                && std::fabs(r.rank - merged.back().rank) < 0.4f) {
                if (r.b > merged.back().b) merged.back().b = r.b;
                if (r.rank < merged.back().rank) merged.back().rank = r.rank;
            } else merged.push_back(r);
        }
        std::sort(merged.begin(), merged.end(), [](const R& a, const R& b) {
            return a.rank < b.rank || (a.rank == b.rank && a.media < b.media);
        });
        {
            std::lock_guard<std::mutex> lk(mu);
            std::map<int, std::pair<float, float>> bounds;
            for (const R& r : merged) {
                auto it = bounds.find(r.media);
                if (it == bounds.end()) bounds[r.media] = {r.a, r.b};
                else {
                    it->second.first = std::min(it->second.first, r.a);
                    it->second.second = std::max(it->second.second, r.b);
                }
            }
            for (auto it = slots.begin(); it != slots.end();) {
                auto w = bounds.find(it->first);
                if (w == bounds.end()) {
                    it = slots.erase(it);
                    continue;
                }
                Slot& s = it->second;
                float a = w->second.first;
                float b = w->second.second;
                std::vector<Frame> keep;
                keep.reserve(s.frames.size());
                for (auto& f : s.frames) {
                    if (f.pts >= a - 0.15f && f.pts <= b + 1.0f) keep.push_back(std::move(f));
                }
                s.frames.swap(keep);
                if (s.frames.empty()) it = slots.erase(it);
                else ++it;
            }
            for (auto it = done.begin(); it != done.end();) {
                auto w = bounds.find(it->first);
                if (w == bounds.end()) { it = done.erase(it); continue; }
                float a = w->second.first;
                float b = w->second.second;
                auto sp = it->second.begin();
                while (sp != it->second.end()) {
                    if (sp->b < a - 0.2f || sp->a > b + 0.2f) sp = it->second.erase(sp);
                    else ++sp;
                }
                if (it->second.empty()) it = done.erase(it);
                else ++it;
            }
            uint64_t sum = 0;
            for (auto& kv : slots) {
                kv.second.bytes = 0;
                for (const Frame& f : kv.second.frames) kv.second.bytes += f.rgba.size();
                sum += kv.second.bytes;
            }
            usedBytes = sum;
        }
        double want = 0, got = 0;
        {
            std::lock_guard<std::mutex> lk(mu);
            for (const R& r : merged) {
                double len = std::max(0.04f, r.b - r.a);
                want += len;
                auto it = slots.find(r.media);
                int n = 0;
                if (it != slots.end()) {
                    for (const Frame& f : it->second.frames)
                        if (f.pts + 0.02f >= r.a && f.pts <= r.b + 0.02f) n++;
                }
                got += std::min(len, n / 30.0);
            }
        }
        pct = want <= 0.01 ? 100 : (int)std::lround(got / want * 100.0);
        if (pct > 100) pct = 100;
        int best = -1;
        int side = -1;
        auto nearReady = [&](const R& r) {
            if (r.image) return Has(r.media, 0.0f);
            float head = std::min(r.b, r.a + 1.0f);
            float ahead = std::min(r.b, head + 1.5f);
            return Has(r.media, head) && Has(r.media, ahead);
        };
        auto isUpcoming = [](float rank) { return rank > -0.75f && rank < 0.0f; };
        for (int i = 0; i < (int)merged.size(); i++) {
            if (isUpcoming(merged[i].rank)) {
                if (side < 0 && !Covered(merged[i].media, merged[i].a, merged[i].b)) side = i;
                continue;
            }
            if (merged[i].rank < -0.75f && nearReady(merged[i])) continue;
            if (best < 0 && !Covered(merged[i].media, merged[i].a, merged[i].b)) best = i;
        }
        if (side >= 0) {
            EnsureAhead();
            bool running = false;
            bool waiting = false;
            int sideMedia = -1;
            float sf = 0, st = 0;
            {
                std::lock_guard<std::mutex> lk(mu);
                running = aheadBusy;
                waiting = hasAhead;
                sideMedia = running ? aheadMedia : aheadPending.media;
                sf = running ? aheadFrom : aheadPending.from;
                st = running ? aheadTo : aheadPending.to;
            }
            bool same = (running || waiting) && sideMedia == merged[side].media
                && merged[side].b >= sf - 0.25f && merged[side].a <= st + 0.25f;
            if (running && !same) aheadGen.fetch_add(1);
            if (!running && !same) {
                Task task;
                task.side = true;
                task.gen = aheadGen.load();
                task.media = merged[side].media;
                task.path = merged[side].path;
                task.from = merged[side].a;
                task.to = merged[side].b;
                task.image = merged[side].image;
                task.protect = -1;
                if (frontClip >= 0) {
                    int guardMedia = clips[frontClip].mediaId;
                    if (guardMedia != task.media) task.protect = guardMedia;
                }
                {
                    std::lock_guard<std::mutex> lk(mu);
                    aheadPending = task;
                    hasAhead = true;
                }
                aheadCv.notify_one();
            }
        }
        if (best < 0) { pct = merged.empty() ? 0 : 100; return; }
        EnsureThread();
        bool isBusy = false;
        int activeMedia = -1;
        float af = 0, at = 0;
        {
            std::lock_guard<std::mutex> lk(mu);
            isBusy = busy;
            activeMedia = decoding.load();
            af = activeFrom;
            at = activeTo;
        }
        if (isBusy) {
            bool useful = false;
            for (const R& r : merged) {
                if (r.media != activeMedia) continue;
                if (r.b >= af - 0.25f && r.a <= at + 0.25f) useful = true;
            }
            bool frontNeeds = false;
            if (!merged.empty() && merged[0].rank < -0.75f && !nearReady(merged[0])) {
                bool otherFile = activeMedia != merged[0].media;
                bool otherSpan = activeMedia == merged[0].media
                    && (at < merged[0].a - 0.30f || af > merged[0].b + 0.30f);
                frontNeeds = otherFile || otherSpan;
            }
            if (!useful || frontNeeds) gen.fetch_add(1);
            return;
        }
        Task task;
        task.gen = gen.load();
        task.media = merged[best].media;
        task.path = merged[best].path;
        task.from = merged[best].a;
        task.to = merged[best].b;
        task.image = merged[best].image;
        task.protect = -1;
        if (merged[best].rank >= -0.75f && frontClip >= 0) {
            int guardMedia = clips[frontClip].mediaId;
            if (guardMedia != task.media) task.protect = guardMedia;
        }
        {
            std::lock_guard<std::mutex> lk(mu);
            pending = task;
            hasTask = true;
        }
        cv.notify_one();
    }
};

PreviewRam gRam;

VideoPlayer* player = nullptr;
int playingMediaId = -1;
int playingClip = -1;
int playerFileId = -1;
VideoPlayer* playerB = nullptr;
int playingMediaIdB = -1;
int playingClipB = -1;
float shownLocalB = -1000.0f;
VideoPlayer* playerUnder = nullptr;
int playingMediaIdUnder = -1;
int playingClipUnder = -1;
float shownLocalUnder = -1000.0f;
VideoPlayer* playerNext = nullptr;
int nextMediaId = -1;
int nextClipIdx = -1;
VideoPlayer* playerGS = nullptr;
int playingGsClip = -1;
int playingGsMedia = -1;
VideoPlayer* gsMore[5] = {};
int gsMoreClip[5] = {-1, -1, -1, -1, -1};
int gsMoreMedia[5] = {-1, -1, -1, -1, -1};
int gsMoreDraw[5] = {-1, -1, -1, -1, -1};
VideoPlayer* playerLib = nullptr;
int libPlayId = -1;
std::vector<int> mediaSel;
int floatMedia = -1;
bool floatMediaOpen = false;
ImVec4 floatMediaRect(0, 0, 0, 0);

float ProbeDuration(const std::string& path) {
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return 10.0f;
    avformat_find_stream_info(fmt, nullptr);
    float d = 10.0f;
    if (fmt->duration > 0) d = (float)fmt->duration / (float)AV_TIME_BASE;
    avformat_close_input(&fmt);
    return (d > 0.05f) ? d : 10.0f;
}

void MakeThumbnail(MediaItem& m) {
    int solid = SolidKindFromPath(m.path);
    if (solid >= 0) {
        EnsureSolidThumbs();
        m.thumb = gSolidTex[solid];
        m.thumbW = 320;
        m.thumbH = 180;
        m.aspect = 16.0f / 9.0f;
        if (m.duration < 0.2f) m.duration = 5.0f;
        return;
    }
    if (m.type != "video" && m.type != "image") return;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, m.path.c_str(), nullptr, nullptr) < 0) return;
    if (avformat_find_stream_info(fmt, nullptr) < 0) { avformat_close_input(&fmt); return; }
    int vs = -1;
    for (unsigned i = 0; i < fmt->nb_streams; i++) {
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { vs = (int)i; break; }
    }
    if (vs < 0) { avformat_close_input(&fmt); return; }
    const AVCodec* codec = avcodec_find_decoder(fmt->streams[vs]->codecpar->codec_id);
    if (!codec) { avformat_close_input(&fmt); return; }
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    avcodec_parameters_to_context(ctx, fmt->streams[vs]->codecpar);
    if (avcodec_open2(ctx, codec, nullptr) < 0) {
        avcodec_free_context(&ctx);
        avformat_close_input(&fmt);
        return;
    }
    if (m.duration > 0.4f) {
        int64_t ts = (int64_t)(0.4 / av_q2d(fmt->streams[vs]->time_base));
        av_seek_frame(fmt, vs, ts, AVSEEK_FLAG_BACKWARD);
    }
    AVPacket* pkt = av_packet_alloc();
    AVFrame* fr = av_frame_alloc();
    bool got = false;
    for (int n = 0; n < 60 && !got; n++) {
        if (av_read_frame(fmt, pkt) < 0) break;
        if (pkt->stream_index == vs && avcodec_send_packet(ctx, pkt) == 0) {
            if (avcodec_receive_frame(ctx, fr) == 0) got = true;
        }
        av_packet_unref(pkt);
    }
    if (got && fr->width > 0 && fr->height > 0) {
        m.aspect = (float)fr->width / (float)fr->height;
        int tw = fr->width, th = fr->height;
        if (tw > 360) { th = std::max(1, th * 360 / tw); tw = 360; }
        int bytes = av_image_get_buffer_size(AV_PIX_FMT_RGBA, tw, th, 1);
        uint8_t* buf = (uint8_t*)av_malloc(bytes);
        AVFrame* rgb = av_frame_alloc();
        av_image_fill_arrays(rgb->data, rgb->linesize, buf, AV_PIX_FMT_RGBA, tw, th, 1);
        SwsContext* sws = sws_getContext(fr->width, fr->height, (AVPixelFormat)fr->format,
                                         tw, th, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (sws && buf) {
            if (PathIsPng(m.path)) KeepSwsAlpha(sws);
            sws_scale(sws, fr->data, fr->linesize, 0, fr->height, rgb->data, rgb->linesize);
            if (!PathIsPng(m.path)) OpaqueIfNoAlpha(rgb->data[0], tw, th, rgb->linesize[0], (AVPixelFormat)fr->format);
            GLuint tex = 0;
            glGenTextures(1, &tex);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgb->data[0]);
            m.thumb = tex;
            m.thumbW = tw;
            m.thumbH = th;
            sws_freeContext(sws);
        }
        av_frame_free(&rgb);
        av_free(buf);
    }
    av_frame_free(&fr);
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    avformat_close_input(&fmt);
}

void CloseAudioSrc(AudioSrc& a) {
    if (a.swr) swr_free(&a.swr);
    if (a.frame) av_frame_free(&a.frame);
    if (a.packet) av_packet_free(&a.packet);
    if (a.codec) avcodec_free_context(&a.codec);
    if (a.fmt) avformat_close_input(&a.fmt);
}

int EnsureAudio(int mediaId) {
    for (int i = 0; i < (int)audioSrcs.size(); i++)
        if (audioSrcs[i].mediaId == mediaId) return i;
    AudioSrc a;
    a.mediaId = mediaId;
    if (mediaId < 0 || mediaId >= (int)media.size()) { a.failed = true; audioSrcs.push_back(std::move(a)); return (int)audioSrcs.size() - 1; }
    if (avformat_open_input(&a.fmt, media[mediaId].path.c_str(), nullptr, nullptr) < 0 ||
        avformat_find_stream_info(a.fmt, nullptr) < 0) {
        a.failed = true;
        audioSrcs.push_back(std::move(a));
        return (int)audioSrcs.size() - 1;
    }
    for (unsigned i = 0; i < a.fmt->nb_streams; i++) {
        if (a.fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) { a.stream = (int)i; break; }
    }
    if (a.stream < 0) {
        a.noAudio = true;
        audioSrcs.push_back(std::move(a));
        return (int)audioSrcs.size() - 1;
    }
    const AVCodec* codec = avcodec_find_decoder(a.fmt->streams[a.stream]->codecpar->codec_id);
    a.codec = codec ? avcodec_alloc_context3(codec) : nullptr;
    if (!a.codec || avcodec_parameters_to_context(a.codec, a.fmt->streams[a.stream]->codecpar) < 0 ||
        avcodec_open2(a.codec, codec, nullptr) < 0 || a.codec->sample_rate <= 0) {
        a.failed = true;
        audioSrcs.push_back(std::move(a));
        return (int)audioSrcs.size() - 1;
    }
    AVChannelLayout outLayout;
    av_channel_layout_default(&outLayout, 2);
    AVChannelLayout fallback;
    const AVChannelLayout* inLay = &a.codec->ch_layout;
    bool usedFallback = false;
    if (a.codec->ch_layout.nb_channels <= 0) {
        av_channel_layout_default(&fallback, 2);
        inLay = &fallback;
        usedFallback = true;
    }
    if (swr_alloc_set_opts2(&a.swr, &outLayout, AV_SAMPLE_FMT_S16, 48000,
                            inLay, a.codec->sample_fmt, a.codec->sample_rate, 0, nullptr) < 0 ||
        !a.swr || swr_init(a.swr) < 0) {
        a.failed = true;
    }
    av_channel_layout_uninit(&outLayout);
    if (usedFallback) av_channel_layout_uninit(&fallback);
    a.frame = av_frame_alloc();
    a.packet = av_packet_alloc();
    audioSrcs.push_back(std::move(a));
    return (int)audioSrcs.size() - 1;
}

void PullSamples(AudioSrc& a, double mediaTime, int count, int16_t* dst, bool backward = false) {
    if (count <= 0) return;
    if (a.failed || a.noAudio || !a.swr || !a.codec) {
        memset(dst, 0, (size_t)count * 2 * sizeof(int16_t));
        return;
    }
    if (mediaTime < 0) mediaTime = 0;
    double from = mediaTime;
    if (backward) {
        from = mediaTime - (double)count / 48000.0;
        if (from < 0) from = 0;
    }
    bool rewind = a.nextTime < 0 || from + (backward ? 0.02 : 0.25) < a.nextTime;
    bool drift = !a.atEnd && a.nextTime >= 0 && std::fabs(a.nextTime - from) > (backward ? 0.04 : 0.25);
    if (rewind || drift) {
        int64_t ts = (int64_t)(from / av_q2d(a.fmt->streams[a.stream]->time_base));
        av_seek_frame(a.fmt, a.stream, ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(a.codec);
        if (a.swr) swr_close(a.swr);
        if (a.swr) swr_init(a.swr);
        a.fifo.clear();
        a.nextTime = -1;
        a.atEnd = false;
    }
    auto takeFrames = [&]() {
        while (avcodec_receive_frame(a.codec, a.frame) == 0) {
            int outCount = (int)av_rescale_rnd(swr_get_delay(a.swr, a.codec->sample_rate) + a.frame->nb_samples,
                                                48000, a.codec->sample_rate, AV_ROUND_UP);
            if (outCount < 1) outCount = 1;
            std::vector<int16_t> tmp((size_t)outCount * 2 + 8);
            uint8_t* outPlanes[1] = { (uint8_t*)tmp.data() };
            int got = swr_convert(a.swr, outPlanes, outCount, (const uint8_t**)a.frame->data, a.frame->nb_samples);
            if (got <= 0) continue;
            double pts = from;
            if (a.frame->best_effort_timestamp != AV_NOPTS_VALUE)
                pts = a.frame->best_effort_timestamp * av_q2d(a.fmt->streams[a.stream]->time_base);
            int start = 0;
            if (a.nextTime < 0) {
                int drop = (int)((from - pts) * 48000.0);
                if (drop >= got) continue;
                if (drop > 0) start = drop;
                a.nextTime = from;
            }
            a.fifo.insert(a.fifo.end(), tmp.begin() + (size_t)start * 2, tmp.begin() + (size_t)got * 2);
        }
    };
    int spins = 0;
    bool eof = false;
    while (!a.atEnd && (int)a.fifo.size() < count * 2 && spins < 1500) {
        spins++;
        takeFrames();
        if ((int)a.fifo.size() >= count * 2) break;
        if (av_read_frame(a.fmt, a.packet) < 0) { a.atEnd = true; eof = true; break; }
        if (a.packet->stream_index == a.stream) {
            int send = avcodec_send_packet(a.codec, a.packet);
            if (send == AVERROR(EAGAIN)) {
                takeFrames();
                send = avcodec_send_packet(a.codec, a.packet);
            }
            if (send == 0) takeFrames();
        }
        av_packet_unref(a.packet);
    }
    if (eof && (int)a.fifo.size() < count * 2) {
        avcodec_send_packet(a.codec, nullptr);
        takeFrames();
        int outCount = 48000;
        std::vector<int16_t> tmp((size_t)outCount * 2 + 8);
        uint8_t* outPlanes[1] = { (uint8_t*)tmp.data() };
        int got = swr_convert(a.swr, outPlanes, outCount, nullptr, 0);
        if (got > 0) a.fifo.insert(a.fifo.end(), tmp.begin(), tmp.begin() + (size_t)got * 2);
    }
    int have = (int)a.fifo.size() / 2;
    int n = std::min(count, have);
    if (n > 0) {
        memcpy(dst, a.fifo.data(), (size_t)n * 2 * sizeof(int16_t));
        a.fifo.erase(a.fifo.begin(), a.fifo.begin() + n * 2);
        if (a.nextTime < 0) a.nextTime = from;
        a.nextTime += n / 48000.0;
        if (backward && n > 1) {
            for (int i = 0; i < n / 2; i++) {
                int j = n - 1 - i;
                std::swap(dst[i * 2], dst[j * 2]);
                std::swap(dst[i * 2 + 1], dst[j * 2 + 1]);
            }
        }
    }
    if (a.atEnd) {
        double step = count / 48000.0;
        if (a.nextTime < 0) a.nextTime = mediaTime;
        if (a.nextTime < mediaTime + step) a.nextTime = mediaTime + step;
    }
    if (n < count) memset(dst + n * 2, 0, (size_t)(count - n) * 2 * sizeof(int16_t));
}

void ResetAllClipFx() {
    for (auto& c : clips) c.fx.clear();
}

static void BiquadCoeffs(float freq, float gainDb, float q, float& b0, float& b1, float& b2, float& a1, float& a2) {
    const float sr = 48000.0f;
    float A = powf(10.0f, gainDb / 40.0f);
    float w = 6.2831853f * freq / sr;
    float cw = cosf(w);
    float alpha = sinf(w) / (2.0f * q);
    float a0 = 1.0f + alpha / A;
    b0 = (1.0f + alpha * A) / a0;
    b1 = (-2.0f * cw) / a0;
    b2 = (1.0f - alpha * A) / a0;
    a1 = (-2.0f * cw) / a0;
    a2 = (1.0f - alpha / A) / a0;
}

static float BiquadStep(float x, float b0, float b1, float b2, float a1, float a2, float& z1, float& z2) {
    float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    if (y > -1.0e-8f && y < 1.0e-8f) y = 0.0f;
    return y;
}

void ApplyClipFx(Clip& c, float* s, int n, double timelineTime) {
    if (!s || n <= 0) return;
    if (c.fx.lastEnd >= 0.0 && fabs(timelineTime - c.fx.lastEnd) > 0.06)
        c.fx.clear();
    c.fx.lastEnd = timelineTime + (double)n / 48000.0;
    if (c.eqOn) {
        const float freqs[8] = {60, 150, 400, 1000, 2500, 6000, 12000, 16000};
        for (int b = 0; b < 8; b++) {
            float g = c.eqGain[b];
            if (g > 12.0f) g = 12.0f;
            if (g < -12.0f) g = -12.0f;
            if (fabsf(g) < 0.05f) continue;
            float b0, b1, b2, a1, a2;
            BiquadCoeffs(freqs[b], g, 1.2f, b0, b1, b2, a1, a2);
            for (int i = 0; i < n; i++) {
                for (int ch = 0; ch < 2; ch++) {
                    float& x = s[i * 2 + ch];
                    x = BiquadStep(x, b0, b1, b2, a1, a2, c.fx.z1[ch][b], c.fx.z2[ch][b]);
                }
            }
        }
    }
    if (c.delayOn) {
        float tempo = c.delayTempo;
        if (tempo < 40.0f) tempo = 40.0f;
        if (tempo > 240.0f) tempo = 240.0f;
        int len = (int)(48000.0f * 60.0f / tempo + 0.5f);
        if (len < 32) len = 32;
        if (len > 96000) len = 96000;
        if (c.fx.delayLen != len) {
            c.fx.delay.assign((size_t)len * 2, 0.0f);
            c.fx.delayPos = 0;
            c.fx.delayLen = len;
        }
        const float fb = 0.38f;
        const float wet = 0.42f;
        for (int i = 0; i < n; i++) {
            int p = c.fx.delayPos;
            if (p < 0 || p >= len) p = 0;
            for (int ch = 0; ch < 2; ch++) {
                float d = c.fx.delay[(size_t)p * 2 + ch];
                float x = s[i * 2 + ch];
                c.fx.delay[(size_t)p * 2 + ch] = x + d * fb;
                s[i * 2 + ch] = x + d * wet;
            }
            p++;
            if (p >= len) p = 0;
            c.fx.delayPos = p;
        }
    }
    if (c.reverbOn) {
        static const int combLen[4] = {1216, 1296, 1408, 1472};
        static const int apLen[2] = {225, 556};
        for (int ch = 0; ch < 2; ch++) {
            for (int k = 0; k < 4; k++) {
                if ((int)c.fx.comb[ch][k].size() != combLen[k]) {
                    c.fx.comb[ch][k].assign(combLen[k], 0.0f);
                    c.fx.combPos[ch][k] = 0;
                }
            }
            for (int k = 0; k < 2; k++) {
                if ((int)c.fx.ap[ch][k].size() != apLen[k]) {
                    c.fx.ap[ch][k].assign(apLen[k], 0.0f);
                    c.fx.apPos[ch][k] = 0;
                }
            }
        }
        float rt = c.reverbTime;
        if (rt < 0.15f) rt = 0.15f;
        if (rt > 6.0f) rt = 6.0f;
        float fb[4];
        for (int k = 0; k < 4; k++) {
            fb[k] = expf(-3.0f * ((float)combLen[k] / 48000.0f) / rt);
            if (fb[k] > 0.92f) fb[k] = 0.92f;
            if (fb[k] < 0.05f) fb[k] = 0.05f;
        }
        for (int i = 0; i < n; i++) {
            for (int ch = 0; ch < 2; ch++) {
                float x = s[i * 2 + ch];
                float acc = 0.0f;
                for (int k = 0; k < 4; k++) {
                    int len = combLen[k];
                    int p = c.fx.combPos[ch][k];
                    if (p < 0 || p >= len) p = 0;
                    float y = c.fx.comb[ch][k][p];
                    c.fx.comb[ch][k][p] = x + y * fb[k];
                    p++;
                    if (p >= len) p = 0;
                    c.fx.combPos[ch][k] = p;
                    acc += y;
                }
                acc *= 0.25f;
                for (int k = 0; k < 2; k++) {
                    int len = apLen[k];
                    int p = c.fx.apPos[ch][k];
                    if (p < 0 || p >= len) p = 0;
                    float buf = c.fx.ap[ch][k][p];
                    float y = buf - 0.5f * acc;
                    c.fx.ap[ch][k][p] = acc + 0.5f * buf;
                    p++;
                    if (p >= len) p = 0;
                    c.fx.apPos[ch][k] = p;
                    acc = y;
                }
                float y = x * 0.72f + acc * 0.45f;
                if (y > 30000.0f) y = 30000.0f;
                if (y < -30000.0f) y = -30000.0f;
                s[i * 2 + ch] = y;
            }
        }
    }
}

void ResetAudioSync() {
    for (auto& a : audioSrcs) a.nextTime = -1;
    if (audioDev) SDL_ClearQueuedAudio(audioDev);
    ResetAllClipFx();
}

void SetPlaying(bool play) {
    if (play == isPlaying) return;
    isPlaying = play;
    ResetAudioSync();
    if (audioDev) SDL_PauseAudioDevice(audioDev, play ? 0 : 1);
}

static float VolumeEdge(float local, float dur, float inSec, float outSec) {
    if (dur <= 0.0001f) return 1.0f;
    if (local < 0) local = 0;
    if (local > dur) local = dur;
    float f = 1.0f;
    if (inSec > 0.02f && local < inSec) f = local / inSec;
    if (outSec > 0.02f) {
        float tail = dur - local;
        if (tail < outSec) {
            float d = tail / outSec;
            if (d < f) f = d;
        }
    }
    if (f < 0) f = 0;
    if (f > 1) f = 1;
    return f;
}

static float RampAt(float local, float dur, float inSec, float outSec);
bool TransitionForClip(int clip, float t, int& a, int& b, float& progress, std::string& id);

float GainAt(const Clip& c, float localTime) {
    if (c.duration <= 0.0001f) return 1.0f;
    if (localTime < 0) localTime = 0;
    if (localTime > c.duration) localTime = c.duration;
    float g = 1.0f;
    if (!c.volume.empty()) {
        float n = localTime / c.duration;
        if (n <= c.volume.front().norm) g = c.volume.front().gain;
        else if (n >= c.volume.back().norm) g = c.volume.back().gain;
        else {
            for (size_t i = 1; i < c.volume.size(); i++) {
                if (n <= c.volume[i].norm) {
                    float d = c.volume[i].norm - c.volume[i - 1].norm;
                    float u = d > 0.0001f ? (n - c.volume[i - 1].norm) / d : 0.0f;
                    g = c.volume[i - 1].gain + (c.volume[i].gain - c.volume[i - 1].gain) * u;
                    break;
                }
            }
        }
    }
    float fadeDur = std::min(0.75f, c.duration * 0.45f);
    if (fadeDur < 0.02f) fadeDur = 0.02f;
    if (c.volIn > 0.02f || c.volOut > 0.02f) {
        g *= VolumeEdge(localTime, c.duration, c.volIn, c.volOut);
    } else {
        if (c.fadeIn) g *= std::min(1.0f, localTime / fadeDur);
        if (c.fadeOut) g *= std::min(1.0f, (c.duration - localTime) / fadeDur);
    }
    if (g < 0) g = 0;
    if (g > 1) g = 1;
    int idx = -1;
    for (int i = 0; i < (int)clips.size(); i++) {
        if (&clips[i] == &c) { idx = i; break; }
    }
    if (idx >= 0) {
        int a = -1, b = -1;
        float prog = 0;
        std::string tid;
        if (TransitionForClip(idx, c.startTime + localTime, a, b, prog, tid)) {
            float w = 1.0f;
            if (idx == a) w = std::cos(prog * 1.57079632679f);
            else if (idx == b) w = std::sin(prog * 1.57079632679f);
            g *= w;
        }
    }
    if (g < 0) g = 0;
    if (g > 1) g = 1;
    return g;
}

static float RampAt(float local, float dur, float inSec, float outSec) {
    if (dur <= 0.0001f) return 1.0f;
    if (local < 0) local = 0;
    if (local > dur) local = dur;
    if (inSec <= 0.02f && outSec <= 0.02f) return 1.0f;
    float o = 1.0f;
    if (inSec > 0.02f && local < inSec) o = local / inSec;
    if (outSec > 0.02f) {
        float tail = dur - local;
        if (tail < outSec) {
            float fall = tail / outSec;
            if (fall < o) o = fall;
        }
    }
    if (o < 0) o = 0;
    if (o > 1) o = 1;
    return o;
}

static float OpacityAt(const Clip& c, float localTime) {
    return RampAt(localTime, c.duration, c.opIn, c.opOut);
}

void MixTimeline(double timelineTime, int sampleCount, int16_t* dst) {
    if (!dst || sampleCount <= 0) return;
    std::vector<int32_t> mix((size_t)sampleCount * 2, 0);
    std::vector<float> shaped((size_t)sampleCount * 2);
    for (int ci = 0; ci < (int)clips.size(); ci++) {
        Clip& c = clips[ci];
        if (c.mediaId < 0 || c.mediaId >= (int)media.size()) continue;
        if (c.muted) continue;
        if (media[c.mediaId].type == "image") continue;
        float tail = 0.0f;
        if (c.reverbOn) tail = std::max(tail, std::min(5.0f, c.reverbTime));
        if (c.delayOn) tail = std::max(tail, 180.0f / std::max(40.0f, c.delayTempo));
        if (timelineTime < c.startTime || timelineTime >= c.startTime + c.duration + tail) continue;
        bool live = timelineTime < c.startTime + c.duration;
        float local = (float)(timelineTime - c.startTime);
        float blockDur = sampleCount / 48000.0f;
        float g0 = GainAt(c, std::min(local, c.duration));
        float g1 = GainAt(c, std::min(local + blockDur, c.duration));
        std::fill(shaped.begin(), shaped.end(), 0.0f);
        if (live) {
            int idx = EnsureAudio(c.mediaId);
            if (audioSrcs[idx].noAudio || audioSrcs[idx].failed) continue;
            double t0 = ClipMediaAt(c, local);
            double t1 = ClipMediaAt(c, local + blockDur);
            int srcN = std::max(1, (int)std::lround(std::fabs(t1 - t0) * 48000.0));
            std::vector<int16_t> src((size_t)srcN * 2, 0);
            PullSamples(audioSrcs[idx], t0, srcN, src.data(), c.reverse);
            for (int i = 0; i < sampleCount; i++) {
                float pos = (sampleCount <= 1) ? 0.0f : (float)i * (float)(srcN - 1) / (float)(sampleCount - 1);
                int i0 = (int)pos;
                int i1 = std::min(srcN - 1, i0 + 1);
                float fr = pos - (float)i0;
                for (int ch = 0; ch < 2; ch++) {
                    shaped[i * 2 + ch] = src[(size_t)i0 * 2 + ch] * (1.0f - fr) + src[(size_t)i1 * 2 + ch] * fr;
                }
            }
        }
        if (c.eqOn || c.delayOn || c.reverbOn)
            ApplyClipFx(c, shaped.data(), sampleCount, timelineTime);
        for (int i = 0; i < sampleCount; i++) {
            float g = g0 + (g1 - g0) * ((float)i / (float)sampleCount);
            mix[i * 2] += (int32_t)(shaped[i * 2] * g);
            mix[i * 2 + 1] += (int32_t)(shaped[i * 2 + 1] * g);
        }
    }
    float mg = masterGain;
    if (mg < 0.0f) mg = 0.0f;
    if (mg > 1.5f) mg = 1.5f;
    float pkL = 0.0f, pkR = 0.0f;
    for (int i = 0; i < sampleCount; i++) {
        for (int ch = 0; ch < 2; ch++) {
            float s = (float)mix[i * 2 + ch] * mg;
            if (s > 32767.0f) s = 32767.0f;
            if (s < -32768.0f) s = -32768.0f;
            dst[i * 2 + ch] = (int16_t)s;
            float a = std::fabs(s) / 32768.0f;
            if (ch == 0) { if (a > pkL) pkL = a; }
            else if (a > pkR) pkR = a;
        }
    }
    if (pkL > masterRawL) masterRawL = pkL;
    if (pkR > masterRawR) masterRawR = pkR;
}

static double ProjectEnd() {
    double end = 0;
    for (const auto& c : clips) {
        double e = (double)c.startTime + (double)c.duration;
        if (c.reverbOn) e += std::min(5.0, (double)c.reverbTime);
        if (c.delayOn) e += 180.0 / std::max(40.0f, c.delayTempo);
        end = std::max(end, e);
    }
    for (const auto& s : subs) end = std::max(end, (double)s.start + (double)s.duration);
    for (const auto& t : titles) end = std::max(end, (double)t.start + (double)t.duration);
    return end;
}

static void MixOneClip(int ci, double timelineTime, int sampleCount, int16_t* dst) {
    if (!dst || sampleCount <= 0) return;
    memset(dst, 0, (size_t)sampleCount * 2 * sizeof(int16_t));
    if (ci < 0 || ci >= (int)clips.size()) return;
    Clip& c = clips[ci];
    if (c.mediaId < 0 || c.mediaId >= (int)media.size() || c.muted) return;
    if (media[c.mediaId].type == "image") return;
    if (timelineTime < c.startTime || timelineTime >= c.startTime + c.duration) return;
    int idx = EnsureAudio(c.mediaId);
    if (audioSrcs[idx].noAudio || audioSrcs[idx].failed) return;
    float local = (float)(timelineTime - c.startTime);
    float blockDur = sampleCount / 48000.0f;
    double t0 = ClipMediaAt(c, local);
    double t1 = ClipMediaAt(c, local + blockDur);
    int srcN = std::max(1, (int)std::lround(std::fabs(t1 - t0) * 48000.0));
    std::vector<int16_t> src((size_t)srcN * 2, 0);
    PullSamples(audioSrcs[idx], t0, srcN, src.data(), c.reverse);
    float g0 = GainAt(c, std::min(local, c.duration));
    float g1 = GainAt(c, std::min(local + blockDur, c.duration));
    for (int i = 0; i < sampleCount; i++) {
        float pos = (sampleCount <= 1) ? 0.0f : (float)i * (float)(srcN - 1) / (float)(sampleCount - 1);
        int i0 = (int)pos;
        int i1 = std::min(srcN - 1, i0 + 1);
        float fr = pos - (float)i0;
        float g = g0 + (g1 - g0) * ((float)i / (float)sampleCount);
        for (int ch = 0; ch < 2; ch++) {
            float s = src[(size_t)i0 * 2 + ch] * (1.0f - fr) + src[(size_t)i1 * 2 + ch] * fr;
            int v = (int)(s * g);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            dst[i * 2 + ch] = (int16_t)v;
        }
    }
}

static bool ClipCanSpeak(int ci) {
    if (ci < 0 || ci >= (int)clips.size()) return false;
    const Clip& c = clips[ci];
    if (c.muted || c.duration < 0.3f || c.mediaId < 0 || c.mediaId >= (int)media.size()) return false;
    if (media[c.mediaId].type == "image") return false;
    int idx = EnsureAudio(c.mediaId);
    return !audioSrcs[idx].noAudio && !audioSrcs[idx].failed;
}

static const char* TrackLabel(int track) {
    static const char* base[] = {"V1", "V2", "V3", "A1", "A2", "A3", "GS"};
    static const char* extraA[] = {"A4", "A5", "A6", "A7", "A8"};
    static const char* extraG[] = {"GS2", "GS3", "GS4", "GS5", "GS6"};
    if (track >= 0 && track <= 6) return base[track];
    if (track >= 7 && track <= 11) return extraA[track - 7];
    if (track >= 12 && track <= 16) return extraG[track - 12];
    return "clip";
}

static void BuildSpeechSpans(const std::vector<float>& pcm, std::vector<std::pair<int, int>>& spans) {
    spans.clear();
    const int hop = 1600;
    const float thresh = 0.01f;
    int speechStart = -1;
    int lastSpeech = -1;
    auto closeSpan = [&](int a, int b) {
        if (b - a < 1600 * 3) return;
        const int piece = 16000 * 4;
        int p = a;
        while (p < b) {
            int e = std::min(b, p + piece);
            if (b - e < 16000) e = b;
            spans.push_back({p, e});
            if (e <= p) break;
            p = e;
        }
    };
    for (int i = 0; i + hop <= (int)pcm.size(); i += hop) {
        double energy = 0;
        for (int k = 0; k < hop; k++) energy += (double)pcm[i + k] * pcm[i + k];
        float rms = std::sqrt((float)(energy / hop));
        if (rms >= thresh) {
            if (speechStart < 0) speechStart = i;
            lastSpeech = i + hop;
        } else if (speechStart >= 0 && i - lastSpeech > 16000 * 0.45) {
            closeSpan(speechStart, lastSpeech);
            speechStart = -1;
        }
    }
    if (speechStart >= 0) closeSpan(speechStart, std::max(lastSpeech, speechStart + hop));
}

static void SplitTimedText(float start, float end, const std::string& text, std::vector<AsrSeg>& out) {
    std::vector<std::string> bits;
    std::string cur;
    for (size_t i = 0; i < text.size();) {
        unsigned char c = (unsigned char)text[i];
        int need = c < 0x80 ? 1 : ((c & 0xE0) == 0xC0 ? 2 : ((c & 0xF0) == 0xE0 ? 3 : 4));
        if (need < 1 || i + (size_t)need > text.size()) need = 1;
        cur.append(text, i, (size_t)need);
        i += (size_t)need;
        bool brk = c == '.' || c == '!' || c == '?' || c == '\n';
        if (brk && cur.size() > 1) {
            size_t a = 0;
            while (a < cur.size() && cur[a] == ' ') a++;
            size_t b = cur.size();
            while (b > a && (cur[b - 1] == ' ' || cur[b - 1] == '\n')) b--;
            if (b > a) bits.push_back(cur.substr(a, b - a));
            cur.clear();
        }
    }
    if (!cur.empty()) {
        size_t a = 0;
        while (a < cur.size() && cur[a] == ' ') a++;
        size_t b = cur.size();
        while (b > a && cur[b - 1] == ' ') b--;
        if (b > a) bits.push_back(cur.substr(a, b - a));
    }
    if (bits.empty()) return;
    float dur = std::max(0.25f, end - start);
    int weight = 0;
    for (const auto& bit : bits) weight += std::max(1, (int)bit.size());
    float t = start;
    for (size_t i = 0; i < bits.size(); i++) {
        float d = dur * (float)std::max(1, (int)bits[i].size()) / (float)weight;
        if (i + 1 == bits.size()) d = std::max(0.25f, end - t);
        AsrSeg s;
        s.start = t;
        s.end = t + std::max(0.25f, d);
        s.text = bits[i];
        out.push_back(s);
        t = s.end;
    }
}

struct AsrRead {
    AVFormatContext* fmt = nullptr;
    AVCodecContext* codec = nullptr;
    SwrContext* swr = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* pkt = nullptr;
    int stream = -1;
    bool eof = false;
    double origin = 0;
    int want = 0;
    int gotTotal = 0;
    int packets = 0;
    int audioPackets = 0;
    double lastPts = -1;
    void Close() {
        if (pkt) av_packet_free(&pkt);
        if (frame) av_frame_free(&frame);
        if (swr) swr_free(&swr);
        if (codec) avcodec_free_context(&codec);
        if (fmt) avformat_close_input(&fmt);
        *this = AsrRead();
    }
    bool Open(const Clip& c) {
        Close();
        if (c.mediaId < 0 || c.mediaId >= (int)media.size()) return false;
        origin = std::max(0.0, (double)c.sourceOffset);
        want = std::max(1, (int)std::lround((double)SourceSpan(c) * 48000.0));
        auto tryOpen = [&](bool ignoreEdit) -> bool {
            Close();
            want = std::max(1, (int)std::lround((double)SourceSpan(c) * 48000.0));
            origin = std::max(0.0, (double)c.sourceOffset);
            AVDictionary* opt = nullptr;
            if (ignoreEdit) av_dict_set(&opt, "ignore_editlist", "1", 0);
            if (avformat_open_input(&fmt, media[c.mediaId].path.c_str(), nullptr, &opt) < 0) {
                av_dict_free(&opt);
                return false;
            }
            av_dict_free(&opt);
            if (avformat_find_stream_info(fmt, nullptr) < 0) return false;
            stream = -1;
            for (unsigned i = 0; i < fmt->nb_streams; i++) {
                if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) { stream = (int)i; break; }
            }
            if (stream < 0) return false;
            const AVCodec* dec = avcodec_find_decoder(fmt->streams[stream]->codecpar->codec_id);
            codec = dec ? avcodec_alloc_context3(dec) : nullptr;
            if (!codec || avcodec_parameters_to_context(codec, fmt->streams[stream]->codecpar) < 0 || avcodec_open2(codec, dec, nullptr) < 0)
                return false;
            AVChannelLayout outLayout;
            av_channel_layout_default(&outLayout, 2);
            AVChannelLayout fallback;
            const AVChannelLayout* inLay = &codec->ch_layout;
            bool usedFallback = codec->ch_layout.nb_channels <= 0;
            if (usedFallback) {
                av_channel_layout_default(&fallback, 2);
                inLay = &fallback;
            }
            int ok = swr_alloc_set_opts2(&swr, &outLayout, AV_SAMPLE_FMT_S16, 48000, inLay, codec->sample_fmt, codec->sample_rate, 0, nullptr);
            av_channel_layout_uninit(&outLayout);
            if (usedFallback) av_channel_layout_uninit(&fallback);
            if (ok < 0 || !swr || swr_init(swr) < 0) return false;
            frame = av_frame_alloc();
            pkt = av_packet_alloc();
            if (origin > 0.02) {
                av_seek_frame(fmt, -1, (int64_t)(origin * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
                avcodec_flush_buffers(codec);
            }
            return true;
        };
        if (!tryOpen(true)) {
            Close();
            if (!tryOpen(false)) { Close(); return false; }
        } else {
            AVStream* st = fmt->streams[stream];
            double listed = (st->duration > 0) ? st->duration * av_q2d(st->time_base) : 0;
            if (listed > 0.2 && listed + 0.3 < c.duration) {
                Close();
                if (tryOpen(false)) {
                    AVStream* st2 = fmt->streams[stream];
                    double listed2 = (st2->duration > 0) ? st2->duration * av_q2d(st2->time_base) : 0;
                    if (listed2 + 0.05 < listed) {
                        Close();
                        tryOpen(true);
                    }
                } else tryOpen(true);
            }
        }
        if (!fmt || stream < 0) return false;
        AVStream* st = fmt->streams[stream];
        double listed = (st->duration > 0) ? st->duration * av_q2d(st->time_base) : -1;
        char line[320];
        snprintf(line, sizeof(line), "decode %s %s rate=%d ch=%d stream=%.2fs from=%.2f want=%.2fs",
                 avcodec_get_name(codec->codec_id), TrackLabel(c.track), codec->sample_rate, codec->ch_layout.nb_channels,
                 listed, origin, want / 48000.0);
        AsrLog(line);
        return true;
    }
    void Take() {
        while (avcodec_receive_frame(codec, frame) == 0) {
            int outCount = (int)av_rescale_rnd(swr_get_delay(swr, codec->sample_rate) + frame->nb_samples, 48000, codec->sample_rate, AV_ROUND_UP);
            if (outCount < 1) outCount = 1;
            std::vector<int16_t> tmp((size_t)outCount * 2 + 8);
            uint8_t* planes[1] = { (uint8_t*)tmp.data() };
            int got = swr_convert(swr, planes, outCount, (const uint8_t**)frame->data, frame->nb_samples);
            if (got <= 0) continue;
            double pts = origin;
            if (frame->best_effort_timestamp != AV_NOPTS_VALUE)
                pts = frame->best_effort_timestamp * av_q2d(fmt->streams[stream]->time_base);
            lastPts = pts;
            int start = 0;
            if (gotTotal == 0) {
                int drop = (int)((origin - pts) * 48000.0);
                if (drop >= got) continue;
                if (drop > 0) start = drop;
            }
            fifo.insert(fifo.end(), tmp.begin() + (size_t)start * 2, tmp.begin() + (size_t)got * 2);
        }
    }
    std::vector<int16_t> fifo;
    int Pull(std::vector<int16_t>& dst, int count) {
        dst.assign((size_t)count * 2, 0);
        if (!fmt || eof || want <= 0) return 0;
        int need = std::min(count, want);
        int guard = 0;
        while ((int)fifo.size() / 2 < need && !eof && guard < 20000) {
            guard++;
            Take();
            if ((int)fifo.size() / 2 >= need) break;
            if (av_read_frame(fmt, pkt) < 0) { eof = true; break; }
            packets++;
            if (pkt->stream_index == stream) {
                audioPackets++;
                int send = avcodec_send_packet(codec, pkt);
                if (send == AVERROR(EAGAIN)) { Take(); send = avcodec_send_packet(codec, pkt); }
                if (send == 0) Take();
            }
            av_packet_unref(pkt);
        }
        if (eof) {
            avcodec_send_packet(codec, nullptr);
            Take();
            std::vector<int16_t> tmp(48000 * 2);
            uint8_t* planes[1] = { (uint8_t*)tmp.data() };
            int got = swr_convert(swr, planes, 48000, nullptr, 0);
            if (got > 0) fifo.insert(fifo.end(), tmp.begin(), tmp.begin() + (size_t)got * 2);
        }
        int have = std::min(need, (int)fifo.size() / 2);
        if (have > 0) {
            memcpy(dst.data(), fifo.data(), (size_t)have * 2 * sizeof(int16_t));
            fifo.erase(fifo.begin(), fifo.begin() + (size_t)have * 2);
            gotTotal += have;
            want -= have;
        }
        return have;
    }
};
static AsrRead asrRead;

static void AsrPump() {
    if (!asrOn) return;
    if (asrPhase == 0) {
        std::string err;
        if (!AsrOpen(err)) {
            asrOn = false;
            previewStatus = err;
            return;
        }
        asrPhase = 1;
        asrList.clear();
        AsrLog("---- timeline clips ----");
        for (int i = 0; i < (int)clips.size(); i++) {
            const Clip& c = clips[i];
            const char* why = "queued";
            if (c.muted) why = "skip muted";
            else if (c.duration < 0.3f) why = "skip short";
            else if (c.mediaId < 0 || c.mediaId >= (int)media.size()) why = "skip no media";
            else if (media[c.mediaId].type == "image") why = "skip image";
            else if (!ClipCanSpeak(i)) why = "skip no audio stream";
            char line[768];
            std::string path = (c.mediaId >= 0 && c.mediaId < (int)media.size()) ? media[c.mediaId].path : "";
            snprintf(line, sizeof(line), "clip %d %s start=%.2f dur=%.2f %s %s",
                     i, TrackLabel(c.track), c.startTime, c.duration, why, path.c_str());
            AsrLog(line);
            if (why[0] == 'q' && (IsVideoTrack(c.track) || IsAudioTrack(c.track) || IsGsTrack(c.track))) asrList.push_back(i);
        }
        std::sort(asrList.begin(), asrList.end(), [](int a, int b) {
            if (clips[a].track != clips[b].track) return clips[a].track < clips[b].track;
            return clips[a].startTime < clips[b].startTime;
        });
        asrListPos = 0;
        asrPcm.clear();
        asrSegs.clear();
        asrCursor = 0;
        asrChunk = 0;
        asrSpans.clear();
        asrSpanPos = 0;
        asrSpansReady = false;
        if (asrList.empty()) {
            asrOn = false;
            asrRead.Close();
            AsrClose();
            previewStatus = "No audio clips to transcribe";
            return;
        }
        previewStatus = std::string("Reading ") + TrackLabel(clips[asrList[0]].track);
        return;
    }
    if (asrListPos < 0 || asrListPos >= (int)asrList.size()) {
        subs.clear();
        std::sort(asrSegs.begin(), asrSegs.end(), [](const AsrSeg& a, const AsrSeg& b) { return a.start < b.start; });
        for (const AsrSeg& s : asrSegs) {
            Subtitle sub;
            sub.start = std::max(0.0f, s.start);
            sub.duration = std::max(0.35f, s.end - s.start);
            sub.text = s.text;
            subs.push_back(sub);
        }
        SplitLongSubs();
        asrOn = false;
        asrPcm.clear();
        asrPcm.shrink_to_fit();
        asrRead.Close();
        AsrClose();
        previewStatus = subs.empty() ? "No speech found" : ("Subtitles " + std::to_string(subs.size()));
        AsrLog("result subtitles=" + std::to_string(subs.size()));
        for (size_t i = 0; i < subs.size(); i++) {
            std::string one = subs[i].text;
            for (char& ch : one) if (ch == '\n' || ch == '\r') ch = ' ';
            char head[80];
            snprintf(head, sizeof(head), "sub %d %.2f+%.2f ", (int)i, subs[i].start, subs[i].duration);
            AsrLog(std::string(head) + one);
        }
        return;
    }
    int ci = asrList[asrListPos];
    const Clip& c = clips[ci];
    if (asrPhase == 1) {
        if (asrPcm.empty()) {
            asrCursor = c.startTime;
            asrSpeed = c.ramp ? ClipAvgSpeed(c) : (c.speed < 0.05f ? 1.0f : c.speed);
            if (!asrRead.Open(c)) {
                AsrLog(std::string("decode failed ") + TrackLabel(c.track));
                asrRead.Close();
                asrListPos++;
                return;
            }
            char line[256];
            snprintf(line, sizeof(line), "read clip %d %s timeline %.2f-%.2f", ci, TrackLabel(c.track), c.startTime, c.startTime + c.duration);
            AsrLog(line);
        }
        if (asrRead.want <= 0 || asrRead.eof) {
            char line[200];
            snprintf(line, sizeof(line), "audio end %.2fs packets=%d audioPackets=%d lastPts=%.2f eof=%d",
                     asrRead.gotTotal / 48000.0, asrRead.packets, asrRead.audioPackets, asrRead.lastPts, asrRead.eof ? 1 : 0);
            AsrLog(line);
            asrRead.Close();
            asrPhase = 2;
            asrOff = 0;
            asrSpansReady = false;
            asrBase = c.startTime;
            previewStatus = std::string("Transcribing ") + TrackLabel(c.track);
            return;
        }
        const int n48 = 48000;
        std::vector<int16_t> block;
        int have = asrRead.Pull(block, n48);
        if (have <= 0) {
            asrRead.eof = true;
            return;
        }
        asrPcm.reserve(asrPcm.size() + 16000);
        double energy = 0;
        float peak = 0;
        int use = std::min(have, n48);
        for (int i = 0; i < use; i++) {
            float a = std::fabs((float)block[(size_t)i * 2]) / 32768.0f;
            float b = std::fabs((float)block[(size_t)i * 2 + 1]) / 32768.0f;
            peak = std::max(peak, std::max(a, b));
        }
        int outN = std::max(1, use / 3);
        for (int i = 0; i < outN; i++) {
            int j = i * 3;
            if (j + 2 >= use) break;
            float l = block[(size_t)j * 2] + block[(size_t)(j + 1) * 2] + block[(size_t)(j + 2) * 2];
            float r = block[(size_t)j * 2 + 1] + block[(size_t)(j + 1) * 2 + 1] + block[(size_t)(j + 2) * 2 + 1];
            float sample = (l + r) / 6.0f / 32768.0f;
            energy += (double)sample * sample;
            asrPcm.push_back(sample);
        }
        asrCursor += use / 48000.0;
        int sec = (int)((asrRead.gotTotal) / 48000.0);
        if (sec <= 8 || sec % 5 == 0) {
            char line[180];
            snprintf(line, sizeof(line), "audio %s t=%.1f rms=%.4f peak=%.3f lastPts=%.2f",
                     TrackLabel(c.track), asrRead.gotTotal / 48000.0 - use / 48000.0, std::sqrt(energy / std::max(1, outN)), peak, asrRead.lastPts);
            AsrLog(line);
        }
        int pct = c.duration > 0 ? (int)(100.0 * (asrRead.gotTotal / 48000.0) / (c.duration * asrSpeed)) : 100;
        previewStatus = std::string("Reading ") + TrackLabel(c.track) + " " + std::to_string(pct) + "%";
        return;
    }
    if (!asrSpansReady) {
        asrSpansReady = true;
        asrOff = 0;
        float peak = 0;
        double energy = 0;
        for (float s : asrPcm) {
            peak = std::max(peak, std::fabs(s));
            energy += (double)s * s;
        }
        char head[180];
        snprintf(head, sizeof(head), "pcm %.2fs rms=%.4f peak=%.3f %s",
                 asrPcm.size() / 16000.0, asrPcm.empty() ? 0.0 : std::sqrt(energy / asrPcm.size()), peak, TrackLabel(c.track));
        AsrLog(head);
        if (asrPcm.size() < 1600) {
            asrListPos++;
            asrPcm.clear();
            asrPhase = 1;
            asrSpansReady = false;
        }
        return;
    }
    if (asrOff >= (int)asrPcm.size()) {
        asrListPos++;
        asrPcm.clear();
        asrPhase = 1;
        asrSpansReady = false;
        return;
    }
    const int window = 16000 * 20;
    int off = asrOff;
    int n = std::min(window, (int)asrPcm.size() - off);
    float origin = off / 16000.0f;
    previewStatus = std::string("Transcribing ") + TrackLabel(c.track) + " " + std::to_string((int)origin) + "s";
    std::vector<AsrSeg> part;
    std::string err;
    if (!AsrTranscribeChunk(asrPcm.data() + off, n, origin, asrLang, part, err)) {
        asrOn = false;
        asrRead.Close();
        AsrClose();
        previewStatus = err;
        return;
    }
    for (const AsrSeg& s : part) {
        if (s.text.empty()) continue;
        float t0 = asrBase + s.start / asrSpeed;
        float t1 = asrBase + s.end / asrSpeed;
        SplitTimedText(t0, std::max(t0 + 0.25f, t1), s.text, asrSegs);
    }
    if (part.empty()) AsrLog("window produced no words");
    float covered = 0.0f;
    if (!part.empty()) covered = part.back().end - origin;
    float span = n / 16000.0f;
    int advance = n;
    if (!part.empty() && covered + 0.8f < span) {
        int from = off + std::max(0, (int)(covered * 16000.0f));
        double tail = 0;
        int cnt = 0;
        for (int i = from; i < off + n && i < (int)asrPcm.size(); i++) { tail += (double)asrPcm[i] * asrPcm[i]; cnt++; }
        if (cnt > 0 && tail / cnt > 0.00004) {
            advance = std::max(16000, (int)(covered * 16000.0f));
            if (advance > n) advance = n;
            AsrLog("model stopped early, continuing");
        }
    }
    if (advance < 1) advance = 1;
    asrOff += advance;
}

void QueueAudioBlock(double timelineTime, int sampleCount) {
    if (!audioDev || sampleCount <= 0) return;
    std::vector<int16_t> out((size_t)sampleCount * 2);
    MixTimeline(timelineTime, sampleCount, out.data());
    SDL_QueueAudio(audioDev, out.data(), (Uint32)(out.size() * sizeof(int16_t)));
}

void PumpAudio() {
    if (!audioDev || !isPlaying || draggingPlayhead || previewScrub) return;
    double queued = SDL_GetQueuedAudioSize(audioDev) / (48000.0 * 4.0);
    double t = currentTime + queued;
    int guard = 0;
    while (queued < 0.18 && guard < 5) {
        int n = 2048;
        QueueAudioBlock(t, n);
        t += n / 48000.0;
        queued += n / 48000.0;
        guard++;
    }
}
struct ExpDec {
    int mediaId = -1;
    AVFormatContext* fmt = nullptr;
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* pkt = nullptr;
    SwsContext* sws = nullptr;
    SwsContext* fit = nullptr;
    int stream = -1;
    int rw = 0, rh = 0;
    int fitW = 0, fitH = 0;
    double lastPts = -1;
    bool failed = false;
    bool imageDone = false;
    bool opaque = false;
    std::vector<uint8_t> rgba;
    std::vector<uint8_t> fitted;
    double srcFps = 0;
    double holdPts[2] = {-1, -1};
    std::vector<uint8_t> hold[2];
    int holdW = 0, holdH = 0;
    int holdSlot = 0;
    HwDec* hw = nullptr;
};

struct ExportSession {
    bool active = false;
    bool headerWritten = false;
    bool videoOnly = false;
    std::string path;
    std::string status;
    int w = 0, h = 0, fps = 30;
    int frameIndex = 0;
    int total = 0;
    int aFrameSize = 1024;
    double timelineEnd = 0;
    int64_t audioWritten = 0;
    int64_t aPts = 0;
    AVFormatContext* fmt = nullptr;
    AVCodecContext* vctx = nullptr;
    AVCodecContext* actx = nullptr;
    AVStream* vst = nullptr;
    AVStream* ast = nullptr;
    AVFrame* vframe = nullptr;
    AVFrame* aframe = nullptr;
    SwsContext* toYuv = nullptr;
    SwrContext* swr = nullptr;
    AVPacket* pkt = nullptr;
    std::vector<ExpDec> decs;
    std::vector<uint8_t> canvas;
    std::vector<int16_t> afifo;
    bool rifeOn = false;
    bool audioOnly = false;
    int64_t audioTotal = 0;
    bool burnSubs = true;
    int rifeFails = 0;
    int phase = 0;
    int outFps = 0;
    int baseFps = 0;
    std::string finalPath;
    std::string tempPath;
    AVFormatContext* rifeIn = nullptr;
    AVFormatContext* rifeAudio = nullptr;
    AVCodecContext* rifeDec = nullptr;
    AVFrame* rifeFrame = nullptr;
    AVPacket* rifePkt = nullptr;
    SwsContext* rifeSws = nullptr;
    int rifeStream = -1;
    std::vector<uint8_t> prevRGBA, nextRGBA, rifeMid;
    bool haveNext = false;
    bool emitMid = false;
    int rifeFactor = 2;
    int rifeSlot = 0;

    void CloseAll();
    bool Begin(const std::string& outPath, int width, int height, int framesPerSec, bool useRife, bool burn);
    bool BeginMp3(const std::string& outPath);
    void Step();
    void StepMp3();
    void StepRife();
    bool BeginRifePass();
    void SealPass();
    bool ReadRifeFrame(std::vector<uint8_t>& dst);
    void ReleasePassDecoder();
    void Cancel();
    void Fail(const char* msg);
    void Finish(bool ok);
    bool WriteEncoded(AVCodecContext* ctx, AVStream* st);
    bool DrainAudio(bool padFinal);
    int OpenDec(int mediaId);
    bool ReadOne(ExpDec& d);
    bool EnsureFrame(int mediaId, double mediaTime);
    bool HoldFrame(ExpDec& d, double want, std::vector<uint8_t>& dst, int& rw, int& rh);
    bool HoldFrameView(ExpDec& d, double want, const uint8_t*& data, int& rw, int& rh);
    bool RifePair(int mediaId, double mediaT, float speed, std::vector<uint8_t>& out, int& rw, int& rh);
    void BlitToCanvas(int idx, const Clip* place = nullptr, float cover = 1.0f, float local = -1.0f);
};

void FitInside(int sw, int sh, int dw, int dh, int& ox, int& oy, int& fw, int& fh) {
    if (sw < 1 || sh < 1) { fw = dw; fh = dh; ox = oy = 0; return; }
    double sa = (double)sw / (double)sh;
    double da = (double)dw / (double)dh;
    if (sa > da) { fw = dw; fh = (int)(dw / sa); }
    else { fh = dh; fw = (int)(dh * sa); }
    if (fw < 2) fw = 2;
    if (fh < 2) fh = 2;
    fw &= ~1;
    fh &= ~1;
    ox = ((dw - fw) / 2) & ~1;
    oy = ((dh - fh) / 2) & ~1;
    if (ox < 0) ox = 0;
    if (oy < 0) oy = 0;
}

void ExportSession::CloseAll() {
    active = false;
    for (auto& d : decs) {
        if (d.fit) sws_freeContext(d.fit);
        if (d.sws) sws_freeContext(d.sws);
        if (d.frame) av_frame_free(&d.frame);
        if (d.pkt) av_packet_free(&d.pkt);
        if (d.ctx) avcodec_free_context(&d.ctx);
        if (d.hw) { d.hw->Free(); delete d.hw; d.hw = nullptr; }
        if (d.fmt) avformat_close_input(&d.fmt);
        d.fit = nullptr;
        d.sws = nullptr;
    }
    decs.clear();
    if (swr) swr_free(&swr);
    if (toYuv) { sws_freeContext(toYuv); toYuv = nullptr; }
    if (vframe) av_frame_free(&vframe);
    if (aframe) av_frame_free(&aframe);
    if (pkt) av_packet_free(&pkt);
    if (vctx) avcodec_free_context(&vctx);
    if (actx) avcodec_free_context(&actx);
    if (fmt) {
        if (fmt->pb) avio_closep(&fmt->pb);
        avformat_free_context(fmt);
        fmt = nullptr;
    }
    vst = nullptr;
    ast = nullptr;
    canvas.clear();
    afifo.clear();
    headerWritten = false;
    audioOnly = false;
    audioTotal = 0;
    ReleasePassDecoder();
    if (!tempPath.empty()) { ::remove(tempPath.c_str()); tempPath.clear(); }
    if (rifeOn) RifeShutdown();
    rifeOn = false;
    rifeFails = 0;
    phase = 0;
    outFps = 0;
    baseFps = 0;
    rifeFactor = 2;
    rifeSlot = 0;
    finalPath.clear();
}

void ExportSession::Fail(const char* msg) {
    status = msg ? msg : "Export failed";
    previewStatus = status;
    if (headerWritten && fmt) {
        if (vctx && vst) { avcodec_send_frame(vctx, nullptr); WriteEncoded(vctx, vst); }
        if (actx && ast) { avcodec_send_frame(actx, nullptr); WriteEncoded(actx, ast); }
        av_write_trailer(fmt);
        headerWritten = false;
    }
    CloseAll();
}

bool ExportSession::WriteEncoded(AVCodecContext* ctx, AVStream* st) {
    if (!ctx || !st || !fmt) return false;
    if (!pkt) pkt = av_packet_alloc();
    while (pkt) {
        av_packet_unref(pkt);
        int r = avcodec_receive_packet(ctx, pkt);
        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) return true;
        if (r < 0) return false;
        av_packet_rescale_ts(pkt, ctx->time_base, st->time_base);
        pkt->stream_index = st->index;
        r = av_interleaved_write_frame(fmt, pkt);
        if (r < 0) return false;
    }
    return false;
}

bool ExportSession::DrainAudio(bool padFinal) {
    if (!actx || !aframe || !swr) return true;
    if (padFinal && !afifo.empty() && (int)afifo.size() / 2 < aFrameSize)
        afifo.resize((size_t)aFrameSize * 2, 0);
    while ((int)afifo.size() / 2 >= aFrameSize) {
        if (av_frame_make_writable(aframe) < 0) return false;
        const uint8_t* inData[1] = { (const uint8_t*)afifo.data() };
        int got = swr_convert(swr, aframe->data, aFrameSize, inData, aFrameSize);
        if (got <= 0) return false;
        aframe->nb_samples = got;
        aframe->pts = aPts;
        aPts += got;
        afifo.erase(afifo.begin(), afifo.begin() + (size_t)aFrameSize * 2);
        if (avcodec_send_frame(actx, aframe) < 0) return false;
        if (!WriteEncoded(actx, ast)) return false;
    }
    return true;
}

int ExportSession::OpenDec(int mediaId) {
    for (int i = 0; i < (int)decs.size(); i++)
        if (decs[i].mediaId == mediaId) return i;
    ExpDec d;
    d.mediaId = mediaId;
    if (mediaId >= 0 && mediaId < (int)media.size() && IsSolidPath(media[mediaId].path)) {
        BuildSolidPixels(SolidKindFromPath(media[mediaId].path), d.rgba, 640, 360);
        d.rw = 640;
        d.rh = 360;
        d.lastPts = 0;
        d.imageDone = true;
        decs.push_back(std::move(d));
        return (int)decs.size() - 1;
    }
    if (mediaId < 0 || mediaId >= (int)media.size() ||
        avformat_open_input(&d.fmt, media[mediaId].path.c_str(), nullptr, nullptr) < 0 ||
        avformat_find_stream_info(d.fmt, nullptr) < 0) {
        d.failed = true;
        decs.push_back(std::move(d));
        return (int)decs.size() - 1;
    }
    for (unsigned i = 0; i < d.fmt->nb_streams; i++) {
        if (d.fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { d.stream = (int)i; break; }
    }
    if (d.stream >= 0) {
        AVRational rate = d.fmt->streams[d.stream]->avg_frame_rate;
        if (rate.num <= 0 || rate.den <= 0) rate = d.fmt->streams[d.stream]->r_frame_rate;
        if (rate.num > 0 && rate.den > 0) d.srcFps = (double)rate.num / (double)rate.den;
        if (d.srcFps < 1.0 || d.srcFps > 240.0) d.srcFps = 0;
    }
    const AVCodec* codec = (d.stream >= 0) ? avcodec_find_decoder(d.fmt->streams[d.stream]->codecpar->codec_id) : nullptr;
    const char* how = "CPU";
    if (d.stream < 0 || !codec ||
        !OpenDecoder(d.ctx, codec, d.fmt->streams[d.stream]->codecpar, d.hw, how)) {
        d.failed = true;
        decs.push_back(std::move(d));
        return (int)decs.size() - 1;
    }
    d.frame = av_frame_alloc();
    d.pkt = av_packet_alloc();
    decs.push_back(std::move(d));
    return (int)decs.size() - 1;
}

bool ExportSession::ReadOne(ExpDec& d) {
    if (!d.fmt || !d.ctx || !d.pkt || !d.frame) return false;
    while (av_read_frame(d.fmt, d.pkt) >= 0) {
        if (d.pkt->stream_index != d.stream) { av_packet_unref(d.pkt); continue; }
        int send = avcodec_send_packet(d.ctx, d.pkt);
        av_packet_unref(d.pkt);
        if (send < 0 && send != AVERROR(EAGAIN)) continue;
        if (avcodec_receive_frame(d.ctx, d.frame) != 0) continue;
        AVFrame* src = DownloadFrame(d.hw, d.frame);
        if (!src || src->width <= 0 || src->height <= 0) continue;
        AVPixelFormat srcFmt = (AVPixelFormat)src->format;
        if (srcFmt == AV_PIX_FMT_NONE) continue;
        if (!d.sws || d.rw != src->width || d.rh != src->height) {
            if (d.sws) sws_freeContext(d.sws);
            d.rw = src->width;
            d.rh = src->height;
            d.sws = sws_getContext(d.rw, d.rh, srcFmt, d.rw, d.rh, AV_PIX_FMT_RGBA,
                                   SWS_BILINEAR, nullptr, nullptr, nullptr);
            if (d.sws && d.mediaId >= 0 && d.mediaId < (int)media.size() && PathIsPng(media[d.mediaId].path))
                KeepSwsAlpha(d.sws);
            d.rgba.assign((size_t)d.rw * (size_t)d.rh * 4, 0);
            if (d.fit) { sws_freeContext(d.fit); d.fit = nullptr; d.fitW = d.fitH = 0; }
        }
        if (!d.sws || d.rgba.empty()) return false;
        uint8_t* dstData[1] = { d.rgba.data() };
        int dstLines[1] = { d.rw * 4 };
        sws_scale(d.sws, src->data, src->linesize, 0, d.rh, dstData, dstLines);
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(srcFmt);
        bool png = d.mediaId >= 0 && d.mediaId < (int)media.size() && PathIsPng(media[d.mediaId].path);
        bool fmtAlpha = desc && (desc->flags & AV_PIX_FMT_FLAG_ALPHA);
        d.opaque = !(fmtAlpha || (png && (fmtAlpha || srcFmt == AV_PIX_FMT_PAL8 || srcFmt == AV_PIX_FMT_RGBA || srcFmt == AV_PIX_FMT_BGRA)));
        if (d.opaque) {
            size_t n = (size_t)d.rw * (size_t)d.rh;
            uint8_t* p = d.rgba.data();
            for (size_t i = 0; i < n; i++) p[i * 4 + 3] = 255;
        }
        if (d.frame->best_effort_timestamp != AV_NOPTS_VALUE)
            d.lastPts = d.frame->best_effort_timestamp * av_q2d(d.fmt->streams[d.stream]->time_base);
        else {
            double step = 1.0 / 30.0;
            if (d.ctx->framerate.num > 0 && d.ctx->framerate.den > 0)
                step = (double)d.ctx->framerate.den / (double)d.ctx->framerate.num;
            d.lastPts = (d.lastPts < 0 ? 0 : d.lastPts) + step;
        }
        return true;
    }
    return false;
}

bool ExportSession::EnsureFrame(int mediaId, double mediaTime) {
    int idx = OpenDec(mediaId);
    if (idx < 0 || idx >= (int)decs.size()) return false;
    ExpDec& d = decs[idx];
    if (mediaId >= 0 && mediaId < (int)media.size() && IsSolidPath(media[mediaId].path))
        return d.rw > 0 && !d.rgba.empty();
    if (d.failed || !d.fmt) return false;
    bool isImage = media[mediaId].type == "image";
    if (isImage && d.imageDone) return d.rw > 0;
    if (mediaTime < 0) mediaTime = 0;
    bool needSeek = !isImage && (d.lastPts < 0 || mediaTime + 0.08 < d.lastPts || mediaTime - d.lastPts > 1.25);
    if (needSeek) {
        int64_t ts = (int64_t)(mediaTime / av_q2d(d.fmt->streams[d.stream]->time_base));
        av_seek_frame(d.fmt, d.stream, ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(d.ctx);
        d.lastPts = -1;
    }
    int guard = 0;
    while (guard++ < 160) {
        if (d.rw > 0 && d.lastPts >= 0 && d.lastPts + 0.0001 >= mediaTime) {
            if (isImage) d.imageDone = true;
            return true;
        }
        if (!ReadOne(d)) break;
        if (isImage) { d.imageDone = true; return d.rw > 0; }
    }
    return d.rw > 0;
}

bool ExportSession::HoldFrame(ExpDec& d, double want, std::vector<uint8_t>& dst, int& rw, int& rh) {
    double tol = 0.45 / std::max(1.0, d.srcFps);
    int best = -1;
    double bestd = 1e9;
    for (int i = 0; i < 2; i++) {
        if (d.holdPts[i] < 0 || d.hold[i].empty()) continue;
        double dd = std::fabs(d.holdPts[i] - want);
        if (dd < bestd) { bestd = dd; best = i; }
    }
    if (best >= 0 && bestd <= tol) {
        dst = d.hold[best];
        rw = d.holdW;
        rh = d.holdH;
        return rw > 0;
    }
    if (d.lastPts >= 0 && want + 0.012 < d.lastPts && d.fmt && d.ctx && d.stream >= 0) {
        int64_t ts = (int64_t)(want / av_q2d(d.fmt->streams[d.stream]->time_base));
        av_seek_frame(d.fmt, d.stream, ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(d.ctx);
        d.lastPts = -1;
    }
    if (!EnsureFrame(d.mediaId, want) || d.rgba.empty()) return false;
    d.holdPts[d.holdSlot] = d.lastPts;
    d.hold[d.holdSlot] = d.rgba;
    d.holdW = d.rw;
    d.holdH = d.rh;
    d.holdSlot ^= 1;
    dst = d.rgba;
    rw = d.rw;
    rh = d.rh;
    return true;
}

bool ExportSession::HoldFrameView(ExpDec& d, double want, const uint8_t*& data, int& rw, int& rh) {
    double tol = 0.45 / std::max(1.0, d.srcFps);
    int best = -1;
    double bestd = 1e9;
    for (int i = 0; i < 2; i++) {
        if (d.holdPts[i] < 0 || d.hold[i].empty()) continue;
        double dd = std::fabs(d.holdPts[i] - want);
        if (dd < bestd) { bestd = dd; best = i; }
    }
    if (best >= 0 && bestd <= tol) {
        data = d.hold[best].data();
        rw = d.holdW;
        rh = d.holdH;
        return data && rw > 0;
    }
    if (d.lastPts >= 0 && want + 0.012 < d.lastPts && d.fmt && d.ctx && d.stream >= 0) {
        int64_t ts = (int64_t)(want / av_q2d(d.fmt->streams[d.stream]->time_base));
        av_seek_frame(d.fmt, d.stream, ts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(d.ctx);
        d.lastPts = -1;
    }
    if (!EnsureFrame(d.mediaId, want) || d.rgba.empty()) return false;
    d.holdPts[d.holdSlot] = d.lastPts;
    d.hold[d.holdSlot] = d.rgba;
    d.holdW = d.rw;
    d.holdH = d.rh;
    int slot = d.holdSlot;
    d.holdSlot ^= 1;
    data = d.hold[slot].data();
    rw = d.holdW;
    rh = d.holdH;
    return data != nullptr;
}

bool ExportSession::RifePair(int mediaId, double mediaT, float speed, std::vector<uint8_t>& out, int& rw, int& rh) {
    if (phase != 1 || !rifeOn || mediaId < 0 || mediaId >= (int)media.size()) return false;
    if (media[mediaId].type == "image") return false;
    int idx = OpenDec(mediaId);
    if (idx < 0 || idx >= (int)decs.size()) return false;
    ExpDec& d = decs[idx];
    if (d.failed || d.srcFps < 1.0) return false;
    double mediaStep = (double)std::max(0.05f, speed) / (double)std::max(1, fps);
    if (mediaStep >= (1.0 / d.srcFps) * 0.92) return false;
    double pos = std::max(0.0, mediaT) * d.srcFps;
    double base = std::floor(pos);
    double frac = pos - base;
    if (frac < 0.04 || frac > 0.96) return false;
    double t0 = base / d.srcFps;
    double t1 = (base + 1.0) / d.srcFps;
    const uint8_t* ap = nullptr;
    const uint8_t* bp = nullptr;
    int aw = 0, ah = 0, bw = 0, bh = 0;
    if (!HoldFrameView(d, t0, ap, aw, ah) || !ap) return false;
    bool haveB = false;
    double tol = 0.45 / d.srcFps;
    for (int i = 0; i < 2; i++) {
        if (d.holdPts[i] >= 0 && std::fabs(d.holdPts[i] - t1) <= tol && !d.hold[i].empty()) haveB = true;
    }
    std::vector<uint8_t> keepA;
    const uint8_t* useA = ap;
    if (!haveB) {
        keepA.assign(ap, ap + (size_t)aw * (size_t)ah * 4);
        useA = keepA.data();
    }
    if (!HoldFrameView(d, t1, bp, bw, bh) || !bp) return false;
    if (aw != bw || ah != bh || aw < 2) return false;
    out.assign((size_t)aw * (size_t)ah * 4, 255);
    if (!RifeRun(useA, bp, aw, ah, (float)frac, out.data())) {
        if (++rifeFails > 2) {
            rifeOn = false;
            previewStatus = "RIFE stopped. Export continues with the original frames.";
        }
        return false;
    }
    rifeFails = 0;
    rw = aw;
    rh = ah;
    return true;
}

struct Motion {
    float ox = 0.0f;
    float oy = 0.0f;
    float scale = 1.0f;
    float rot = 0.0f;
    float alpha = 1.0f;
    float aspect = 1.0f;
};

static const int kAnimCount = 31;

static const char* AnimName(int kind) {
    static const char* names[] = {
        "Drop", "Slide", "Bounce", "Fade Move", "Spin Zoom",
        "Pop", "Swing", "Whip", "Rise", "Shrink",
        "Flip", "Spiral", "Drift", "Punch", "Float", "Flicker",
        "Zoom In", "Zoom Out", "Zoom In+",
        "Spark", "Gather", "Type", "Cascade", "Tumble", "Rain", "Split",
        "Burst", "Wave", "Hinge", "Scramble", "Sides"
    };
    if (kind >= 0 && kind < kAnimCount) return names[kind];
    return "Motion";
}

static void AnimDefaults(int kind, int& dir, float& speed, int& fadeOut, float& zoom, float& spin, float& zoom0, int& fadeIn) {
    dir = 1;
    speed = 1.0f;
    fadeOut = 1;
    zoom = 1.0f;
    spin = 0.0f;
    zoom0 = 0.0f;
    fadeIn = 1;
    if (kind == 0) { dir = 2; fadeOut = 0; }
    else if (kind == 1) { dir = 0; fadeOut = 0; }
    else if (kind == 2) { fadeOut = 0; }
    else if (kind == 4) { spin = 180.0f; }
    else if (kind == 5) { fadeOut = 0; }
    else if (kind == 6) { dir = 0; fadeOut = 0; }
    else if (kind == 7) { dir = 0; speed = 1.6f; fadeOut = 0; }
    else if (kind == 8) { dir = 3; }
    else if (kind == 9) { fadeOut = 0; }
    else if (kind == 10) { fadeOut = 0; }
    else if (kind == 11) { spin = 360.0f; }
    else if (kind == 12) { speed = 0.7f; }
    else if (kind == 13) { fadeOut = 0; }
    else if (kind == 15) { speed = 3.0f; fadeOut = 0; }
    else if (kind == 16 || kind == 17) { fadeOut = 0; }
    else if (kind == 18) { fadeOut = 1; fadeIn = 1; zoom0 = 0.0f; zoom = 1.0f; }
    else if (kind >= 19) { fadeOut = 1; zoom = 1.0f; spin = (kind == 23) ? 160.0f : 0.0f; }
}

static void MigrateAnimSliders(int kind, float& zoom, float& spin) {
    if (kind == 6 && std::fabs(spin - 75.0f) < 0.05f) spin = 0.0f;
    else if (kind == 9 && std::fabs(zoom - 1.7f) < 0.02f) zoom = 1.0f;
    else if (kind == 10 && std::fabs(spin - 20.0f) < 0.05f) spin = 0.0f;
    else if (kind == 13 && std::fabs(zoom - 1.45f) < 0.02f) zoom = 1.0f;
}

static void DirOf(int dir, float& dx, float& dy) {
    dx = 0.0f;
    dy = 0.0f;
    if (dir == 0) dx = -1.15f;
    else if (dir == 1) dx = 1.15f;
    else if (dir == 2) dy = -1.15f;
    else dy = 1.15f;
}

static float EaseOutCubic(float u) {
    if (u < 0.0f) u = 0.0f;
    if (u > 1.0f) u = 1.0f;
    float k = 1.0f - u;
    return 1.0f - k * k * k;
}

static float EaseOutBack(float u) {
    if (u < 0.0f) u = 0.0f;
    if (u > 1.0f) u = 1.0f;
    const float c1 = 1.70158f;
    const float c3 = c1 + 1.0f;
    float k = u - 1.0f;
    return 1.0f + c3 * k * k * k + c1 * k * k;
}

static void IntroSpan(float local, float dur, float speed, int fadeOut, float& raw, float& alpha) {
    if (dur < 0.05f) dur = 0.05f;
    if (speed < 0.25f) speed = 0.25f;
    if (speed > 3.0f) speed = 3.0f;
    if (local < 0.0f) local = 0.0f;
    if (local > dur) local = dur;
    float inDur = dur * (0.42f / speed);
    if (inDur < 0.12f) inDur = 0.12f;
    if (inDur > dur * 0.75f) inDur = dur * 0.75f;
    float outDur = fadeOut ? inDur * 0.85f : 0.0f;
    if (outDur > dur * 0.45f) outDur = dur * 0.45f;
    if (inDur + outDur > dur) {
        float fit = dur / (inDur + outDur);
        inDur *= fit;
        outDur *= fit;
    }
    raw = local >= inDur ? 1.0f : local / inDur;
    if (raw < 0.0f) raw = 0.0f;
    if (raw > 1.0f) raw = 1.0f;
    alpha = 1.0f;
    if (outDur > 0.02f && local > dur - outDur) {
        float o = (local - (dur - outDur)) / outDur;
        if (o < 0.0f) o = 0.0f;
        if (o > 1.0f) o = 1.0f;
        alpha = 1.0f - o;
    }
}

static float SpanU(float local, float dur, float speed) {
    if (dur < 0.05f) dur = 0.05f;
    if (speed < 0.25f) speed = 0.25f;
    if (speed > 3.0f) speed = 3.0f;
    if (local < 0.0f) local = 0.0f;
    float u = (local / dur) * speed;
    if (u < 0.0f) u = 0.0f;
    if (u > 1.0f) u = 1.0f;
    return u;
}

static float EdgeAlpha(float local, float dur, int fadeIn, int fadeOut) {
    float span = dur < 0.05f ? 0.05f : dur;
    if (local < 0.0f) local = 0.0f;
    float edge = span * 0.22f;
    if (edge < 0.12f) edge = 0.12f;
    if (edge > span * 0.40f) edge = span * 0.40f;
    float env = 1.0f;
    if (fadeIn && local < edge) {
        float u = local / edge;
        env *= u * u * (3.0f - 2.0f * u);
    }
    if (fadeOut && local > span - edge) {
        float o = (local - (span - edge)) / edge;
        if (o < 0.0f) o = 0.0f;
        if (o > 1.0f) o = 1.0f;
        float f = o * o * (3.0f - 2.0f * o);
        env *= 1.0f - f;
    }
    return env;
}

static Motion MotionAt(int kind, int dir, float speed, int fadeOut, float zoom, float spin, float local, float dur, float zoom0 = 0.0f, int fadeIn = 1) {
    Motion m;
    if (kind < 0 || kind >= kAnimCount) return m;
    if (dir < 0) dir = 0;
    if (dir > 3) dir = 3;
    if (zoom < 0.2f) zoom = 0.2f;
    if (zoom > 2.5f) zoom = 2.5f;
    if (spin > 360.0f) spin = 360.0f;
    if (spin < -360.0f) spin = -360.0f;
    float raw = 1.0f, alpha = 1.0f;
    IntroSpan(local, dur, speed, fadeOut, raw, alpha);
    float inU = EaseOutCubic(raw);
    float hold = 1.0f - inU;
    float dx = 0.0f, dy = 0.0f;
    DirOf(dir, dx, dy);
    if (kind == 0 || kind == 1 || kind == 3 || kind == 8) {
        m.ox = dx * hold;
        m.oy = dy * hold;
        if (kind == 0) m.scale = 0.92f + 0.08f * inU;
        if (kind == 8) m.scale = 0.96f + 0.04f * inU;
        m.alpha = (kind == 1) ? alpha : inU * alpha;
    } else if (kind == 2 || kind == 5) {
        float b = EaseOutBack(raw);
        m.scale = 0.05f + (zoom - 0.05f) * b;
        m.alpha = (raw > 0.08f ? 1.0f : raw / 0.08f) * alpha;
    } else if (kind == 4) {
        m.scale = 0.05f + (zoom - 0.05f) * inU;
        m.rot = spin * inU;
        m.alpha = inU * alpha;
    } else if (kind == 6) {
        float sign = (dir == 1 || dir == 3) ? -1.0f : 1.0f;
        m.rot = sign * 75.0f * hold;
        m.ox = dx * hold * 0.35f;
        m.oy = dy * hold * 0.15f;
        m.alpha = inU * alpha;
    } else if (kind == 7) {
        float wip = EaseOutBack(raw);
        m.ox = dx * (1.0f - wip);
        m.oy = dy * (1.0f - wip);
        m.alpha = (raw > 0.05f ? 1.0f : raw / 0.05f) * alpha;
    } else if (kind == 9) {
        m.scale = 1.7f + (1.0f - 1.7f) * inU;
        m.alpha = inU * alpha;
    } else if (kind == 10) {
        m.aspect = 0.05f + 0.95f * inU;
        m.rot = 20.0f * hold;
        m.alpha = (raw > 0.04f ? 1.0f : 0.0f) * alpha;
    } else if (kind == 11) {
        m.scale = 0.05f + (zoom - 0.05f) * inU;
        m.rot = spin * inU;
        float ang = hold * 6.2831853f;
        m.ox = std::cos(ang) * hold * 0.55f;
        m.oy = std::sin(ang) * hold * 0.55f;
        m.alpha = inU * alpha;
    } else if (kind == 12) {
        float u = EaseOutCubic(local / (dur < 0.05f ? 0.05f : dur));
        m.ox = dx * (1.0f - u) * 0.65f;
        m.oy = dy * (1.0f - u) * 0.65f;
        float fin = (dur < 0.05f ? 0.05f : dur) * (0.22f / (speed < 0.25f ? 0.25f : speed));
        if (fin < 0.1f) fin = 0.1f;
        float inn = local >= fin ? 1.0f : local / fin;
        m.alpha = inn * alpha;
    } else if (kind == 13) {
        float peak = 1.45f;
        float sc = peak;
        if (raw < 0.45f) sc = peak + (0.92f - peak) * (raw / 0.45f);
        else sc = 0.92f + 0.08f * ((raw - 0.45f) / 0.55f);
        m.scale = sc;
        m.alpha = (raw > 0.08f ? 1.0f : raw / 0.08f) * alpha;
    } else if (kind == 14) {
        m.alpha = inU * alpha;
        m.oy = dy * hold * 0.35f + std::sin(local * 2.4f) * 0.035f * inU;
        m.scale = 0.98f + 0.02f * inU;
    } else if (kind == 15) {
        float hz = speed;
        if (hz < 0.5f) hz = 0.5f;
        if (hz > 8.0f) hz = 8.0f;
        float phase = local * hz;
        phase -= std::floor(phase);
        float blink = phase < 0.5f ? 1.0f : 0.0f;
        float env = 1.0f;
        if (fadeOut) {
            float span = dur < 0.05f ? 0.05f : dur;
            float outDur = span * 0.18f;
            if (outDur < 0.12f) outDur = 0.12f;
            if (outDur > span * 0.45f) outDur = span * 0.45f;
            if (local > span - outDur) {
                float o = (local - (span - outDur)) / outDur;
                if (o < 0.0f) o = 0.0f;
                if (o > 1.0f) o = 1.0f;
                env = 1.0f - o;
            }
        }
        m.alpha = blink * env;
    } else if (kind == 16 || kind == 17) {
        float u = SpanU(local, dur, speed);
        float env = 1.0f;
        if (fadeOut) {
            float span = dur < 0.05f ? 0.05f : dur;
            float outDur = span * 0.18f;
            if (outDur < 0.12f) outDur = 0.12f;
            if (outDur > span * 0.45f) outDur = span * 0.45f;
            if (local > span - outDur) {
                float o = (local - (span - outDur)) / outDur;
                if (o < 0.0f) o = 0.0f;
                if (o > 1.0f) o = 1.0f;
                env = 1.0f - o;
            }
        }
        if (kind == 16) {
            m.scale = EaseOutCubic(u);
        } else {
            float s = u * u * (3.0f - 2.0f * u);
            m.scale = 1.0f + 15.0f * s;
        }
        m.alpha = env;
    } else if (kind == 18) {
        float u = EaseOutCubic(SpanU(local, dur, speed));
        float a0 = zoom0;
        float a1 = zoom;
        if (a0 < 0.0f) a0 = 0.0f;
        if (a1 < 0.0f) a1 = 0.0f;
        if (a0 > 3.0f) a0 = 3.0f;
        if (a1 > 3.0f) a1 = 3.0f;
        m.scale = a0 + (a1 - a0) * u;
        m.alpha = EdgeAlpha(local, dur, fadeIn, fadeOut);
    } else if (kind >= 19) {
        float u = EaseOutCubic(SpanU(local, dur, speed));
        float env = EdgeAlpha(local, dur, 1, fadeOut);
        float travel = zoom;
        if (kind == 19) {
            float rate = 1.7f;
            float ph = local * rate;
            ph -= std::floor(ph);
            float lock = SpanU(local, dur, speed);
            float duty = 0.18f + 0.82f * lock;
            float on = ph < duty ? 1.0f : 0.12f;
            if (lock > 0.96f) on = 1.0f;
            float tail = fadeOut ? EdgeAlpha(local, dur, 0, 1) : 1.0f;
            m.alpha = on * tail;
        } else if (kind == 20) {
            m.ox = (1.0f - u) * 0.72f * travel;
            m.oy = (1.0f - u) * -0.48f * travel;
            m.scale = 0.35f + 0.65f * u;
            m.rot = spin * (1.0f - u);
            m.alpha = u * env;
        } else if (kind == 21) {
            m.alpha = u * env;
        } else if (kind == 22) {
            m.oy = (1.0f - u) * -0.75f * travel;
            m.alpha = u * env;
        } else if (kind == 23) {
            m.scale = u;
            m.rot = spin * (1.0f - u);
            m.alpha = (u > 0.04f ? u : 0.0f) * env;
        } else if (kind == 24) {
            float b = EaseOutBack(SpanU(local, dur, speed));
            m.oy = (1.0f - b) * -0.85f * travel;
            m.alpha = env;
        } else if (kind == 25) {
            m.scale = 0.25f + 0.75f * u;
            m.alpha = u * env;
        } else if (kind == 26) {
            float b = EaseOutBack(SpanU(local, dur, speed));
            if (b < 0.0f) b = 0.0f;
            m.scale = b;
            m.alpha = env;
        } else if (kind == 27) {
            m.oy = std::sin(u * 9.424777f) * (1.0f - u) * 0.40f * travel;
            m.alpha = env;
        } else if (kind == 28) {
            m.aspect = u;
            m.alpha = (u > 0.05f ? 1.0f : 0.0f) * env;
        } else if (kind == 29) {
            m.ox = (1.0f - u) * 0.62f * travel;
            m.alpha = env;
        } else {
            m.ox = (1.0f - u) * -0.80f * travel;
            m.alpha = u * env;
        }
    }
    if (kind < 19 && kind != 2 && kind != 4 && kind != 5 && kind != 11 && kind != 18) {
        float land = zoom;
        if (land < 0.05f) land = 0.05f;
        m.scale *= land;
    }
    if (kind < 19 && kind != 4 && kind != 11)
        m.rot += spin;
    float sLo = (kind == 16 || kind == 18 || kind == 23 || kind == 26) ? 0.0f : 0.05f;
    float sHi = kind == 17 ? 18.0f : 4.0f;
    if (m.scale < sLo) m.scale = sLo;
    if (m.scale > sHi) m.scale = sHi;
    float aLo = kind == 28 ? 0.0f : 0.05f;
    if (m.aspect < aLo) m.aspect = aLo;
    if (m.aspect > 4.0f) m.aspect = 4.0f;
    if (m.alpha < 0.0f) m.alpha = 0.0f;
    if (m.alpha > 1.0f) m.alpha = 1.0f;
    return m;
}

static void PoseClip(const Clip& c, float now, float& ox, float& oy, float& scale, float& aspect, float& rot, float& cover) {
    if (c.anim < 0) return;
    Motion m = MotionAt(c.anim, c.animDir, c.animSpeed, c.animOut, c.animZoom, c.animSpin, now - c.startTime, c.duration, c.animZoom0, c.animIn);
    ox += m.ox;
    oy += m.oy;
    scale *= m.scale;
    aspect *= m.aspect;
    rot += m.rot;
    cover *= m.alpha;
    float op = c.animOpacity;
    if (op < 0.0f) op = 0.0f;
    if (op > 1.0f) op = 1.0f;
    cover *= op;
    float lo = (c.anim == 16 || c.anim == 18 || c.anim == 23 || c.anim == 26) ? 0.0f : 0.05f;
    float hi = c.anim == 17 ? 18.0f : 4.0f;
    if (scale < lo) scale = lo;
    if (scale > hi) scale = hi;
    if (aspect < (c.anim == 28 ? 0.0f : 0.05f)) aspect = c.anim == 28 ? 0.0f : 0.05f;
    if (aspect > 4.0f) aspect = 4.0f;
    if (cover < 0.0f) cover = 0.0f;
    if (cover > 1.0f) cover = 1.0f;
}

static Motion TitleMotion(const TitleCard& card, float now) {
    if (card.anim < 0) return Motion();
    float op = card.animOpacity;
    if (op < 0.0f) op = 0.0f;
    if (op > 1.0f) op = 1.0f;
    if (card.anim >= 19) {
        Motion m;
        m.alpha = EdgeAlpha(now - card.start, card.duration, 0, card.animOut) * op;
        return m;
    }
    Motion m = MotionAt(card.anim, card.animDir, card.animSpeed, card.animOut, card.animZoom, card.animSpin, now - card.start, card.duration, card.animZoom0, card.animIn);
    m.alpha *= op;
    return m;
}

static float SoftCover(float inset, float aa);

static void PaintRectShadow(uint8_t* canvas, int w, int h, float cx, float cy, float hw, float hh, float rad,
                           float amount, float thickPx, bool ringOnly) {
    if (!canvas || amount < 0.012f || thickPx < 0.4f || w < 2 || h < 2) return;
    if (hw < 1.0f) hw = 1.0f;
    if (hh < 1.0f) hh = 1.0f;
    float drop = thickPx * 0.38f;
    float cs = std::cos(rad);
    float sn = std::sin(rad);
    float ext = std::sqrt((hw + thickPx) * (hw + thickPx) + (hh + thickPx) * (hh + thickPx)) + drop + 2.0f;
    int x0 = std::max(0, (int)std::floor(cx - ext));
    int y0 = std::max(0, (int)std::floor(cy - ext));
    int x1 = std::min(w, (int)std::ceil(cx + ext));
    int y1 = std::min(h, (int)std::ceil(cy + ext + drop));
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            float dx = (x + 0.5f) - cx;
            float dy = (y + 0.5f) - (cy + drop);
            float lx = dx * cs + dy * sn;
            float ly = -dx * sn + dy * cs;
            float ox = std::fabs(lx) - hw;
            float oy = std::fabs(ly) - hh;
            float dist = 0.0f;
            if (ox > 0.0f || oy > 0.0f) {
                float ax = ox > 0.0f ? ox : 0.0f;
                float ay = oy > 0.0f ? oy : 0.0f;
                dist = std::sqrt(ax * ax + ay * ay);
            }
            if (dist >= thickPx) continue;
            if (ringOnly && dist <= 0.0f) continue;
            float t = 1.0f - dist / thickPx;
            float s = t * t * (3.0f - 2.0f * t);
            float a = amount * 0.78f * s;
            if (a < 0.004f) continue;
            if (a > 1.0f) a = 1.0f;
            uint8_t* d = canvas + ((size_t)y * (size_t)w + (size_t)x) * 4;
            float inv = 1.0f - a;
            d[0] = (uint8_t)std::lround(d[0] * inv);
            d[1] = (uint8_t)std::lround(d[1] * inv);
            d[2] = (uint8_t)std::lround(d[2] * inv);
        }
    }
}

static float MaskSmooth(float e0, float e1, float x) {
    float t = (x - e0) / (e1 - e0);
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

static float SdBox(float px, float py, float bx, float by) {
    float dx = fabsf(px) - bx;
    float dy = fabsf(py) - by;
    float ax = dx > 0.0f ? dx : 0.0f;
    float ay = dy > 0.0f ? dy : 0.0f;
    float inside = dx > dy ? dx : dy;
    if (inside > 0.0f) inside = 0.0f;
    return sqrtf(ax * ax + ay * ay) + inside;
}

static float MaskField(int kind, float px, float py) {
    if (kind < 0 || kind >= MaskShapeCount()) kind = 0;
    if (kind == 0) return hypotf(px, py) - 1.0f;
    if (kind == 1) {
        float x = fabsf(px) * 0.95f;
        float y = -py * 1.05f;
        if (y + x > 1.0f) {
            float dx = x - 0.25f, dy = y - 0.75f;
            return sqrtf(dx * dx + dy * dy) - 0.353553f;
        }
        float d1x = x, d1y = y - 1.0f;
        float d1 = d1x * d1x + d1y * d1y;
        float mx = 0.5f * std::max(x + y, 0.0f);
        float d2x = x - mx, d2y = y - mx;
        float d2 = d2x * d2x + d2y * d2y;
        float d = sqrtf(d1 < d2 ? d1 : d2);
        return x < y ? -d : d;
    }
    if (kind == 2) return SdBox(px, py, 1.45f, 0.32f);
    if (kind == 3) return fabsf(px) + fabsf(py) - 1.05f;
    if (kind == 4) {
        float ang = atan2f(py, px) + 1.5707963f;
        return hypotf(px, py) - (0.58f + 0.42f * cosf(ang * 5.0f));
    }
    if (kind == 5) return SdBox(px, py, 0.78f, 0.62f) - 0.18f;
    if (kind == 6) return SdBox(px, py, 0.28f, 1.35f);
    float circ = hypotf(px, py < 0.0f ? py : 0.0f) - 0.92f;
    float box = SdBox(px, py - 0.35f, 0.92f, 0.42f);
    return circ < box ? circ : box;
}

#ifdef _WIN32
static bool DecodePlateRgba(const unsigned char* bytes, int nbytes, std::vector<unsigned char>& px, int& w, int& h);
#endif

static std::vector<uint8_t> gMaskCov[32];
static int gMaskImgReady = 0;
static GLuint gMaskAtlas = 0;

static bool EnsureMaskImages() {
    if (gMaskImgReady == 1) return true;
    if (gMaskImgReady < 0) return false;
    gMaskImgReady = -1;
#ifdef _WIN32
    int count = MaskShapeCount();
    if (count < 1 || count > 32) return false;
    for (int i = 0; i < count; i++) {
        int n = 0;
        const unsigned char* bytes = MaskShapePng(i, &n);
        std::vector<unsigned char> px;
        int w = 0, h = 0;
        if (!bytes || n < 32 || !DecodePlateRgba(bytes, n, px, w, h) || w < 8 || h < 8) return false;
        gMaskCov[i].assign(256 * 256, 0);
        for (int y = 0; y < 256; y++) {
            int sy = y * (h - 1) / 255;
            for (int x = 0; x < 256; x++) {
                int sx = x * (w - 1) / 255;
                gMaskCov[i][y * 256 + x] = px[((size_t)sy * w + sx) * 4 + 3];
            }
        }
    }
    gMaskImgReady = 1;
    return true;
#else
    return false;
#endif
}

static float ShapeCover(int kind, float su, float sv) {
    if (kind < 0 || kind >= MaskShapeCount()) kind = 0;
    if (su < 0.0f || su > 1.0f || sv < 0.0f || sv > 1.0f) return 0.0f;
    if (!EnsureMaskImages() || gMaskCov[kind].size() < 256 * 256) return -1.0f;
    float x = su * 255.0f;
    float y = sv * 255.0f;
    int x0 = (int)x;
    int y0 = (int)y;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x0 > 254) x0 = 254;
    if (y0 > 254) y0 = 254;
    float tx = x - (float)x0;
    float ty = y - (float)y0;
    const uint8_t* s = gMaskCov[kind].data();
    float a = s[y0 * 256 + x0];
    float b = s[y0 * 256 + x0 + 1];
    float c = s[(y0 + 1) * 256 + x0];
    float d = s[(y0 + 1) * 256 + x0 + 1];
    float ab = a + (b - a) * tx;
    float cd = c + (d - c) * tx;
    return (ab + (cd - ab) * ty) / 255.0f;
}

static GLuint MaskAtlasTex() {
    if (gMaskAtlas) return gMaskAtlas;
    if (!EnsureMaskImages()) return 0;
    std::vector<uint8_t> rgba((size_t)2048 * 1024 * 4, 0);
    int count = MaskShapeCount();
    if (count > 32) count = 32;
    for (int k = 0; k < count; k++) {
        int col = k % 8;
        int row = k / 8;
        for (int y = 0; y < 256; y++) {
            for (int x = 0; x < 256; x++) {
                uint8_t a = gMaskCov[k][y * 256 + x];
                uint8_t* p = rgba.data() + (((size_t)(row * 256 + y) * 2048 + (col * 256 + x)) * 4);
                p[0] = p[1] = p[2] = 255;
                p[3] = a;
            }
        }
    }
    glGenTextures(1, &gMaskAtlas);
    glBindTexture(GL_TEXTURE_2D, gMaskAtlas);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2048, 1024, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    return gMaskAtlas;
}

static float OneMaskCover(const ClipMask& m, float u, float v) {
    float aspect = m.aspect;
    if (aspect < 0.15f) aspect = 0.15f;
    if (aspect > 4.0f) aspect = 4.0f;
    float sz = m.size < 0.04f ? 0.04f : m.size;
    float px = (u - (0.5f + m.x * 0.5f)) / (sz * aspect);
    float py = (v - (0.5f + m.y * 0.5f)) / sz;
    float su = px * 0.5f + 0.5f;
    float sv = py * 0.5f + 0.5f;
    float base = ShapeCover(m.kind, su, sv);
    if (base >= 0.0f) {
        float feather = m.feather;
        if (feather < 0.0f) feather = 0.0f;
        if (feather > 0.45f) feather = 0.45f;
        float sample = base;
        if (feather > 0.012f) {
            float r = feather * 0.14f;
            float acc = base;
            acc += std::max(0.0f, ShapeCover(m.kind, su + r, sv));
            acc += std::max(0.0f, ShapeCover(m.kind, su - r, sv));
            acc += std::max(0.0f, ShapeCover(m.kind, su, sv + r));
            acc += std::max(0.0f, ShapeCover(m.kind, su, sv - r));
            sample = acc / 5.0f;
        }
        if (sample < 0.0f) sample = 0.0f;
        if (sample > 1.0f) sample = 1.0f;
        float rad = feather * 0.14f;
        if (m.border > rad) rad = m.border * 0.30f;
        float skirt = sample;
        if (rad > 0.004f) {
            float acc = base;
            acc += std::max(0.0f, ShapeCover(m.kind, su + rad, sv));
            acc += std::max(0.0f, ShapeCover(m.kind, su - rad, sv));
            acc += std::max(0.0f, ShapeCover(m.kind, su, sv + rad));
            acc += std::max(0.0f, ShapeCover(m.kind, su, sv - rad));
            float d = rad * 0.7071f;
            acc += std::max(0.0f, ShapeCover(m.kind, su + d, sv + d));
            acc += std::max(0.0f, ShapeCover(m.kind, su - d, sv + d));
            acc += std::max(0.0f, ShapeCover(m.kind, su + d, sv - d));
            acc += std::max(0.0f, ShapeCover(m.kind, su - d, sv - d));
            skirt = acc / 9.0f;
        }
        float op = m.borderOp;
        if (op < 0.0f) op = 0.0f;
        if (op > 1.0f) op = 1.0f;
        float g = MaskSmooth(0.02f, 0.98f, skirt);
        float core = MaskSmooth(0.78f, 0.98f, sample);
        float cover = core > g * op ? core : g * op;
        if (cover < 0.0f) cover = 0.0f;
        if (cover > 1.0f) cover = 1.0f;
        return cover;
    }
    float feather = m.feather;
    if (m.border > feather) feather = m.border * 0.85f;
    if (feather < 0.004f) feather = 0.004f;
    if (feather > 0.6f) feather = 0.6f;
    float field = 1.0f - MaskSmooth(-feather, feather, MaskField(m.kind, px, py));
    float op = m.borderOp;
    if (op < 0.0f) op = 0.0f;
    if (op > 1.0f) op = 1.0f;
    float g = MaskSmooth(0.02f, 0.98f, field);
    float core = MaskSmooth(0.78f, 0.98f, field);
    float cover = core > g * op ? core : g * op;
    if (cover < 0.0f) cover = 0.0f;
    if (cover > 1.0f) cover = 1.0f;
    return cover;
}

static float MaskCoverAt(const Clip* place, float u, float v) {
    if (!place || place->masks.empty()) return 1.0f;
    float c = 0.0f;
    int n = (int)place->masks.size();
    if (n > 4) n = 4;
    for (int i = 0; i < n; i++) {
        float o = OneMaskCover(place->masks[i], u, v);
        if (o > c) c = o;
    }
    return c;
}

static void BlurRgba(std::vector<uint8_t>& img, int w, int h, int rad) {
    if (rad < 1 || w < 3 || h < 3 || img.size() < (size_t)w * h * 4) return;
    if (rad > 16) rad = 16;
    std::vector<uint8_t> tmp(img.size());
    auto pass = [&](bool horiz, const uint8_t* src, uint8_t* dst) {
        int span = horiz ? w : h;
        int lines = horiz ? h : w;
        for (int line = 0; line < lines; line++) {
            for (int i = 0; i < span; i++) {
                int r = 0, g = 0, b = 0, a = 0, n = 0;
                for (int k = -rad; k <= rad; k++) {
                    int j = i + k;
                    if (j < 0) j = 0;
                    if (j >= span) j = span - 1;
                    int x = horiz ? j : line;
                    int y = horiz ? line : j;
                    const uint8_t* p = src + ((size_t)y * w + x) * 4;
                    r += p[0]; g += p[1]; b += p[2]; a += p[3]; n++;
                }
                int x = horiz ? i : line;
                int y = horiz ? line : i;
                uint8_t* d = dst + ((size_t)y * w + x) * 4;
                d[0] = (uint8_t)(r / n);
                d[1] = (uint8_t)(g / n);
                d[2] = (uint8_t)(b / n);
                d[3] = (uint8_t)(a / n);
            }
        }
    };
    pass(true, img.data(), tmp.data());
    pass(false, tmp.data(), img.data());
}

void ExportSession::BlitToCanvas(int idx, const Clip* place, float cover, float local) {
    Clip posed;
    if (place && local >= 0.0f && place->anim >= 0) {
        posed = *place;
        Motion m = MotionAt(posed.anim, posed.animDir, posed.animSpeed, posed.animOut, posed.animZoom, posed.animSpin, local, posed.duration, posed.animZoom0, posed.animIn);
        posed.gsX += m.ox;
        posed.gsY += m.oy;
        posed.gsScale *= m.scale;
        float lo = (posed.anim == 16 || posed.anim == 18) ? 0.0f : 0.05f;
        float hi = posed.anim == 17 ? 18.0f : 4.0f;
        if (posed.gsScale < lo) posed.gsScale = lo;
        if (posed.gsScale > hi) posed.gsScale = hi;
        posed.gsAspect *= m.aspect;
        if (posed.gsAspect < 0.05f) posed.gsAspect = 0.05f;
        if (posed.gsAspect > 4.0f) posed.gsAspect = 4.0f;
        posed.gsRot += m.rot;
        cover *= m.alpha;
        float op = posed.animOpacity;
        if (op < 0.0f) op = 0.0f;
        if (op > 1.0f) op = 1.0f;
        cover *= op;
        place = &posed;
    }
    if (cover < 0.0f) cover = 0.0f;
    if (cover > 1.0f) cover = 1.0f;
    if (cover <= 0.001f) return;
    if (idx < 0 || idx >= (int)decs.size()) return;
    ExpDec& d = decs[idx];
    if (d.rw < 1 || d.rh < 1 || d.rgba.empty()) return;
    int ox, oy, fw, fh;
    FitInside(d.rw, d.rh, w, h, ox, oy, fw, fh);
    if (fw < 2 || fh < 2) return;
    if (!d.fit || d.fitW != fw || d.fitH != fh) {
        if (d.fit) sws_freeContext(d.fit);
        d.fit = sws_getContext(d.rw, d.rh, AV_PIX_FMT_RGBA, fw, fh, AV_PIX_FMT_RGBA,
                               SWS_BILINEAR, nullptr, nullptr, nullptr);
        d.fitW = fw;
        d.fitH = fh;
        d.fitted.assign((size_t)fw * (size_t)fh * 4, 0);
    }
    if (!d.fit || d.fitted.empty()) return;
    uint8_t* sData[1] = { d.rgba.data() };
    int sLines[1] = { d.rw * 4 };
    uint8_t* dData[1] = { d.fitted.data() };
    int dLines[1] = { fw * 4 };
    sws_scale(d.fit, sData, sLines, 0, d.rh, dData, dLines);
    if (place && !place->masks.empty()) {
        float blur = 0.0f;
        int n = (int)place->masks.size();
        if (n > 4) n = 4;
        for (int i = 0; i < n; i++) if (place->masks[i].blur > blur) blur = place->masks[i].blur;
        int rad = (int)std::lround(blur * 14.0f);
        if (rad > 0) BlurRgba(d.fitted, fw, fh, rad);
    }
    bool plain = !place
        || (std::fabs(place->gsX) < 0.0005f && std::fabs(place->gsY) < 0.0005f
            && std::fabs(place->gsScale - 1.0f) < 0.0005f && std::fabs(place->gsAspect - 1.0f) < 0.0005f
            && std::fabs(place->gsRot) < 0.05f);
    auto drop = [&](float scx, float scy, float shw, float shh, float srad) {
        if (!place || place->gsShade < 0.012f) return;
        float px = place->gsShadeSize * ((float)h / 1080.0f);
        PaintRectShadow(canvas.data(), w, h, scx, scy, shw, shh, srad, place->gsShade * cover, px, d.opaque && cover > 0.98f);
    };
    if (plain) {
        drop(ox + fw * 0.5f, oy + fh * 0.5f, fw * 0.5f, fh * 0.5f, 0.0f);
        for (int y = 0; y < fh; y++) {
            size_t dstOff = ((size_t)(oy + y) * (size_t)w + (size_t)ox) * 4;
            const uint8_t* src = d.fitted.data() + (size_t)y * (size_t)fw * 4;
            if (dstOff + (size_t)fw * 4 > canvas.size()) break;
            for (int x = 0; x < fw; x++) {
                const uint8_t* s = src + (size_t)x * 4;
                uint8_t* dst = canvas.data() + dstOff + (size_t)x * 4;
                unsigned a = d.opaque ? 255u : s[3];
                if (place && !place->masks.empty()) a = (unsigned)((float)a * MaskCoverAt(place, ((float)x + 0.5f) / (float)fw, ((float)y + 0.5f) / (float)fh) + 0.5f);
                if (cover < 0.999f) a = (unsigned)((float)a * cover + 0.5f);
                if (a > 255) a = 255;
                if (a >= 250 && cover >= 0.999f) {
                    dst[0] = s[0]; dst[1] = s[1]; dst[2] = s[2]; dst[3] = 255;
                } else if (a > 0) {
                    dst[0] = (uint8_t)((s[0] * a + dst[0] * (255 - a)) / 255);
                    dst[1] = (uint8_t)((s[1] * a + dst[1] * (255 - a)) / 255);
                    dst[2] = (uint8_t)((s[2] * a + dst[2] * (255 - a)) / 255);
                    dst[3] = 255;
                }
            }
        }
        return;
    }
    float aspect = place->gsAspect < 0.05f ? 1.0f : place->gsAspect;
    float cx = ox + fw * 0.5f + place->gsX * (float)fw * 0.5f;
    float cy = oy + fh * 0.5f + place->gsY * (float)fh * 0.5f;
    float hw = fw * 0.5f * place->gsScale * aspect;
    float hh = fh * 0.5f * place->gsScale;
    float rad = place->gsRot * 0.01745329252f;
    drop(cx, cy, hw, hh, rad);
    float cs = std::cos(rad), sn = std::sin(rad);
    bool softEdge = std::fabs(place->gsRot) > 0.4f;
    float aa = softEdge ? 1.25f : 0.0f;
    float ext = std::sqrt(hw * hw + hh * hh) + aa + 2.0f;
    int x0 = std::max(0, (int)std::floor(cx - ext));
    int y0 = std::max(0, (int)std::floor(cy - ext));
    int x1 = std::min(w, (int)std::ceil(cx + ext));
    int y1 = std::min(h, (int)std::ceil(cy + ext));
    const uint8_t* src = d.fitted.data();
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            float dx = (x + 0.5f) - cx;
            float dy = (y + 0.5f) - cy;
            float lx = dx * cs + dy * sn;
            float ly = -dx * sn + dy * cs;
            if (std::fabs(lx) > hw + aa || std::fabs(ly) > hh + aa) continue;
            float cov = 1.0f;
            if (softEdge) {
                float inset = std::min(hw - std::fabs(lx), hh - std::fabs(ly));
                cov = SoftCover(inset, aa);
                if (cov <= 0.004f) continue;
            } else if (lx < -hw || lx > hw || ly < -hh || ly > hh) {
                continue;
            }
            float fx = (lx / (hw * 2.0f) + 0.5f) * (float)fw - 0.5f;
            float fy = (ly / (hh * 2.0f) + 0.5f) * (float)fh - 0.5f;
            if (fx < 0.0f) fx = 0.0f;
            if (fy < 0.0f) fy = 0.0f;
            if (fx > (float)fw - 1.001f) fx = (float)fw - 1.001f;
            if (fy > (float)fh - 1.001f) fy = (float)fh - 1.001f;
            int sx0 = (int)fx;
            int sy0 = (int)fy;
            float tx = fx - (float)sx0;
            float ty = fy - (float)sy0;
            if (sx0 < 0) sx0 = 0;
            if (sy0 < 0) sy0 = 0;
            if (sx0 >= fw) sx0 = fw - 1;
            if (sy0 >= fh) sy0 = fh - 1;
            int sx1 = sx0 + 1 < fw ? sx0 + 1 : sx0;
            int sy1 = sy0 + 1 < fh ? sy0 + 1 : sy0;
            auto pix = [&](int sx, int sy, float& r, float& g, float& b, float& a) {
                const uint8_t* p = src + ((size_t)sy * fw + sx) * 4;
                r = p[0]; g = p[1]; b = p[2]; a = d.opaque ? 255.0f : p[3];
            };
            float r00, g00, b00, a00, r10, g10, b10, a10, r01, g01, b01, a01, r11, g11, b11, a11;
            pix(sx0, sy0, r00, g00, b00, a00);
            pix(sx1, sy0, r10, g10, b10, a10);
            pix(sx0, sy1, r01, g01, b01, a01);
            pix(sx1, sy1, r11, g11, b11, a11);
            float r0 = r00 * (1.0f - tx) + r10 * tx;
            float g0 = g00 * (1.0f - tx) + g10 * tx;
            float b0 = b00 * (1.0f - tx) + b10 * tx;
            float a0 = a00 * (1.0f - tx) + a10 * tx;
            float r1 = r01 * (1.0f - tx) + r11 * tx;
            float g1 = g01 * (1.0f - tx) + g11 * tx;
            float b1 = b01 * (1.0f - tx) + b11 * tx;
            float a1 = a01 * (1.0f - tx) + a11 * tx;
            float rr = r0 * (1.0f - ty) + r1 * ty;
            float gg = g0 * (1.0f - ty) + g1 * ty;
            float bb = b0 * (1.0f - ty) + b1 * ty;
            float aa = (a0 * (1.0f - ty) + a1 * ty) * cov;
            if (place && !place->masks.empty()) aa *= MaskCoverAt(place, (fx + 0.5f) / (float)fw, (fy + 0.5f) / (float)fh);
            if (cover < 0.999f) aa *= cover;
            if (aa < 0.5f) continue;
            uint8_t* dst = canvas.data() + ((size_t)y * w + x) * 4;
            if (aa >= 250.0f) {
                dst[0] = (uint8_t)std::lround(rr);
                dst[1] = (uint8_t)std::lround(gg);
                dst[2] = (uint8_t)std::lround(bb);
                dst[3] = 255;
            } else {
                float inv = (255.0f - aa) / 255.0f;
                float k = aa / 255.0f;
                dst[0] = (uint8_t)std::lround(rr * k + dst[0] * inv);
                dst[1] = (uint8_t)std::lround(gg * k + dst[1] * inv);
                dst[2] = (uint8_t)std::lround(bb * k + dst[2] * inv);
                dst[3] = 255;
            }
        }
    }
}

bool ExportSession::Begin(const std::string& outPath, int width, int height, int framesPerSec, bool useRife, bool burn) {
    CloseAll();
    path = outPath;
    w = width & ~1;
    h = height & ~1;
    fps = framesPerSec;
    if (w < 2 || h < 2 || fps < 1) { status = "Bad export settings"; previewStatus = status; return false; }
    timelineEnd = 0;
    for (const auto& c : clips) {
        double end = (double)c.startTime + (double)c.duration;
        if (c.reverbOn) end += std::min(5.0, (double)c.reverbTime);
        if (c.delayOn) end += 180.0 / std::max(40.0f, c.delayTempo);
        timelineEnd = std::max(timelineEnd, end);
    }
    for (const auto& s : subs) timelineEnd = std::max(timelineEnd, (double)s.start + (double)s.duration);
    for (const auto& t : titles) timelineEnd = std::max(timelineEnd, (double)t.start + (double)t.duration);
    if (timelineEnd < 0.05 || (clips.empty() && subs.empty())) { status = "Nothing to export"; previewStatus = status; return false; }
    path = outPath;
    fps = framesPerSec;
    phase = 0;
    outFps = 0;
    baseFps = framesPerSec;
    rifeFactor = 2;
    rifeSlot = 0;
    finalPath.clear();
    tempPath.clear();
    bool highFps = framesPerSec == 120 || framesPerSec == 240;
    bool triple = framesPerSec == 72;
    if (useRife && (highFps || triple || (framesPerSec >= 48 && (framesPerSec % 2) == 0))) {
        outFps = framesPerSec;
        if (triple) {
            baseFps = 24;
            rifeFactor = 3;
        } else if (highFps) {
            baseFps = 60;
            rifeFactor = framesPerSec / 60;
        } else {
            baseFps = framesPerSec / 2;
            rifeFactor = 2;
        }
        if (rifeFactor < 2) rifeFactor = 2;
        finalPath = outPath;
        tempPath = outPath + ".rife-tmp.mp4";
        path = tempPath;
        fps = baseFps;
        rifeOn = true;
    }
    burnSubs = burn;
    total = (int)std::ceil(timelineEnd * (double)fps);
    if (total < 1) total = 1;
    frameIndex = 0;
    audioWritten = 0;
    aPts = 0;
    videoOnly = false;
    SetPlaying(false);
    ResetAudioSync();

    if (avformat_alloc_output_context2(&fmt, nullptr, "mp4", path.c_str()) < 0 || !fmt) {
        status = "Cannot create mp4"; previewStatus = status; CloseAll(); return false;
    }
    const bool large = (w > 4096 || h > 4096);
    const char* encLabel = "x264";
    const AVCodec* vcodec = nullptr;
    bool useNv = false;
    if (large) {
        vcodec = avcodec_find_encoder_by_name("hevc_nvenc");
        if (vcodec) useNv = true;
        if (!vcodec) vcodec = avcodec_find_encoder_by_name("libx265");
    }
    if (!vcodec) {
        vcodec = avcodec_find_encoder_by_name("h264_nvenc");
        if (vcodec) useNv = true;
    }
    if (!vcodec) {
        useNv = false;
        vcodec = avcodec_find_encoder_by_name("libx264");
    }
    if (!vcodec) vcodec = avcodec_find_encoder_by_name("h264_mf");
    if (!vcodec) vcodec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!vcodec) { status = "H.264 encoder not found"; previewStatus = status; CloseAll(); return false; }
    int64_t br = (int64_t)w * (int64_t)h;
    if (br < 4000000) br = 4000000;
    if (br > 80000000) br = 80000000;
    auto openEnc = [&](const AVCodec* c, bool nv) -> bool {
        if (!c) return false;
        if (vctx) avcodec_free_context(&vctx);
        vctx = avcodec_alloc_context3(c);
        if (!vctx) return false;
        vctx->width = w;
        vctx->height = h;
        vctx->time_base = AVRational{1, fps};
        vctx->framerate = AVRational{fps, 1};
        vctx->gop_size = fps;
        vctx->max_b_frames = 0;
        vctx->pix_fmt = AV_PIX_FMT_YUV420P;
        vctx->bit_rate = br;
        if (fmt->oformat->flags & AVFMT_GLOBALHEADER)
            vctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (nv && vctx->priv_data) {
            av_opt_set(vctx->priv_data, "preset", "p4", 0);
            av_opt_set(vctx->priv_data, "rc", "vbr", 0);
            av_opt_set(vctx->priv_data, "cq", "19", 0);
        } else if (c->name && strcmp(c->name, "libx264") == 0 && vctx->priv_data) {
            av_opt_set(vctx->priv_data, "preset", (w >= 3840 ? "ultrafast" : "veryfast"), 0);
            av_opt_set(vctx->priv_data, "crf", "20", 0);
        } else if (c->name && strcmp(c->name, "libx265") == 0 && vctx->priv_data) {
            av_opt_set(vctx->priv_data, "preset", "ultrafast", 0);
            av_opt_set(vctx->priv_data, "crf", "22", 0);
        }
        return avcodec_open2(vctx, c, nullptr) >= 0;
    };
    if (!openEnc(vcodec, useNv)) {
        useNv = false;
        const AVCodec* fb = avcodec_find_encoder_by_name(large ? "libx265" : "libx264");
        if (!fb) fb = avcodec_find_encoder_by_name("libx264");
        if (!fb) fb = avcodec_find_encoder_by_name("h264_mf");
        if (!fb) fb = avcodec_find_encoder(AV_CODEC_ID_H264);
        vcodec = fb;
        if (!openEnc(vcodec, false)) {
            status = "Cannot open video encoder"; previewStatus = status; CloseAll(); return false;
        }
    }
    if (useNv) encLabel = large ? "HEVC NVENC" : "NVENC";
    else if (vcodec && vcodec->name && strstr(vcodec->name, "265")) encLabel = "x265";
    else if (vcodec && vcodec->name && strstr(vcodec->name, "mf")) encLabel = "MediaFoundation";
    else encLabel = "x264";
    vst = avformat_new_stream(fmt, nullptr);
    if (!vst) { status = "Cannot add video stream"; previewStatus = status; CloseAll(); return false; }
    avcodec_parameters_from_context(vst->codecpar, vctx);
    vst->time_base = vctx->time_base;

    const AVCodec* acodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (acodec) {
        AVCodecContext* tryA = avcodec_alloc_context3(acodec);
        tryA->sample_rate = 48000;
        tryA->bit_rate = 192000;
        tryA->time_base = AVRational{1, 48000};
        tryA->sample_fmt = AV_SAMPLE_FMT_FLTP;
        av_channel_layout_default(&tryA->ch_layout, 2);
        if (fmt->oformat->flags & AVFMT_GLOBALHEADER)
            tryA->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        AVChannelLayout inLay;
        av_channel_layout_default(&inLay, 2);
        SwrContext* trySwr = nullptr;
        bool audioOk = avcodec_open2(tryA, acodec, nullptr) >= 0;
        if (audioOk) {
            audioOk = swr_alloc_set_opts2(&trySwr, &tryA->ch_layout, tryA->sample_fmt, 48000,
                                          &inLay, AV_SAMPLE_FMT_S16, 48000, 0, nullptr) >= 0
                      && trySwr && swr_init(trySwr) >= 0;
        }
        av_channel_layout_uninit(&inLay);
        if (!audioOk) {
            if (trySwr) swr_free(&trySwr);
            avcodec_free_context(&tryA);
            videoOnly = true;
        } else {
            actx = tryA;
            swr = trySwr;
            aFrameSize = actx->frame_size > 0 ? actx->frame_size : 1024;
            ast = avformat_new_stream(fmt, nullptr);
            if (!ast) { status = "Cannot add audio stream"; previewStatus = status; CloseAll(); return false; }
            avcodec_parameters_from_context(ast->codecpar, actx);
            ast->time_base = actx->time_base;
            aframe = av_frame_alloc();
            aframe->format = actx->sample_fmt;
            aframe->nb_samples = aFrameSize;
            aframe->sample_rate = 48000;
            av_channel_layout_copy(&aframe->ch_layout, &actx->ch_layout);
            if (av_frame_get_buffer(aframe, 0) < 0) {
                status = "Audio buffer failed"; previewStatus = status; CloseAll(); return false;
            }
        }
    } else {
        videoOnly = true;
    }

    if (avio_open(&fmt->pb, path.c_str(), AVIO_FLAG_WRITE) < 0) {
        status = "Cannot open output file"; previewStatus = status; CloseAll(); return false;
    }
    AVDictionary* opt = nullptr;
    av_dict_set(&opt, "movflags", "+faststart", 0);
    if (avformat_write_header(fmt, &opt) < 0) {
        av_dict_free(&opt);
        status = "Cannot write mp4 header"; previewStatus = status; CloseAll(); return false;
    }
    av_dict_free(&opt);
    headerWritten = true;

    vframe = av_frame_alloc();
    vframe->format = vctx->pix_fmt;
    vframe->width = w;
    vframe->height = h;
    if (av_frame_get_buffer(vframe, 32) < 0) { Fail("Out of memory"); return false; }
    toYuv = sws_getContext(w, h, AV_PIX_FMT_RGBA, w, h, vctx->pix_fmt, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!toYuv) { Fail("Scaler failed"); return false; }
    canvas.assign((size_t)w * (size_t)h * 4, 0);
    pkt = av_packet_alloc();
    active = true;
    char buf[192];
    int showW = w;
    int showH = h;
    int showFps = rifeOn ? outFps : framesPerSec;
    const char* later = rifeOn ? " then RIFE" : "";
    snprintf(buf, sizeof(buf), "Exporting %dx%d %d fps %s%s%s", showW, showH, showFps, encLabel, videoOnly ? " (no audio)" : "", later);
    status = buf;
    previewStatus = status;
    return true;
}

bool ExportSession::BeginMp3(const std::string& outPath) {
    CloseAll();
    path = outPath;
    timelineEnd = ProjectEnd();
    if (timelineEnd < 0.05 || clips.empty()) {
        status = "Nothing to export";
        previewStatus = status;
        return false;
    }
    if (avformat_alloc_output_context2(&fmt, nullptr, "mp3", path.c_str()) < 0 || !fmt) {
        status = "Cannot create mp3";
        previewStatus = status;
        CloseAll();
        return false;
    }
    const char* names[] = {"libmp3lame", "mp3_mf", "libshine", nullptr};
    const AVSampleFormat tries[] = {AV_SAMPLE_FMT_S16P, AV_SAMPLE_FMT_FLTP, AV_SAMPLE_FMT_S16};
    bool saw = false;
    for (int n = 0; n < 4 && !actx; n++) {
        const AVCodec* c = names[n] ? avcodec_find_encoder_by_name(names[n]) : avcodec_find_encoder(AV_CODEC_ID_MP3);
        if (!c) continue;
        saw = true;
        for (int i = 0; i < 3 && !actx; i++) {
            AVCodecContext* tryA = avcodec_alloc_context3(c);
            if (!tryA) continue;
            tryA->sample_rate = 48000;
            tryA->bit_rate = 192000;
            tryA->sample_fmt = tries[i];
            tryA->time_base = AVRational{1, 48000};
            av_channel_layout_default(&tryA->ch_layout, 2);
            if (fmt->oformat->flags & AVFMT_GLOBALHEADER)
                tryA->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
            if (avcodec_open2(tryA, c, nullptr) >= 0) actx = tryA;
            else avcodec_free_context(&tryA);
        }
    }
    if (!actx) {
        status = saw ? "Cannot open MP3 encoder" : "MP3 encoder not found";
        previewStatus = status;
        CloseAll();
        return false;
    }
    AVChannelLayout inLay;
    av_channel_layout_default(&inLay, 2);
    int swrOk = swr_alloc_set_opts2(&swr, &actx->ch_layout, actx->sample_fmt, 48000,
                                    &inLay, AV_SAMPLE_FMT_S16, 48000, 0, nullptr);
    av_channel_layout_uninit(&inLay);
    if (swrOk < 0 || !swr || swr_init(swr) < 0) {
        status = "Cannot open MP3 encoder";
        previewStatus = status;
        CloseAll();
        return false;
    }
    aFrameSize = actx->frame_size > 0 ? actx->frame_size : 1152;
    ast = avformat_new_stream(fmt, nullptr);
    if (!ast) {
        status = "Cannot add audio stream";
        previewStatus = status;
        CloseAll();
        return false;
    }
    avcodec_parameters_from_context(ast->codecpar, actx);
    ast->time_base = actx->time_base;
    aframe = av_frame_alloc();
    if (!aframe) {
        status = "Audio buffer failed";
        previewStatus = status;
        CloseAll();
        return false;
    }
    aframe->format = actx->sample_fmt;
    aframe->nb_samples = aFrameSize;
    aframe->sample_rate = 48000;
    av_channel_layout_copy(&aframe->ch_layout, &actx->ch_layout);
    if (av_frame_get_buffer(aframe, 0) < 0) {
        status = "Audio buffer failed";
        previewStatus = status;
        CloseAll();
        return false;
    }
    if (avio_open(&fmt->pb, path.c_str(), AVIO_FLAG_WRITE) < 0) {
        status = "Cannot open output file";
        previewStatus = status;
        CloseAll();
        return false;
    }
    if (avformat_write_header(fmt, nullptr) < 0) {
        status = "Cannot write mp3 header";
        previewStatus = status;
        CloseAll();
        return false;
    }
    headerWritten = true;
    pkt = av_packet_alloc();
    audioOnly = true;
    rifeOn = false;
    phase = 0;
    fps = 0;
    w = 0;
    h = 0;
    audioWritten = 0;
    aPts = 0;
    audioTotal = (int64_t)std::ceil(timelineEnd * 48000.0);
    if (audioTotal < 1) audioTotal = 1;
    total = (int)((audioTotal + aFrameSize - 1) / aFrameSize);
    if (total < 1) total = 1;
    frameIndex = 0;
    active = true;
    SetPlaying(false);
    ResetAudioSync();
    status = "Exporting audio MP3";
    previewStatus = status;
    return true;
}

bool TransitionForClip(int clip, float t, int& a, int& b, float& progress, std::string& id);
float ClipLocalTime(int clipIdx, float timelineT);
int ClipBelow(int above, float t);

static float Clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

static float BusHash(int x, int y, int frame) {
    unsigned n = (unsigned)(x * 374761393 + y * 668265263 + frame * 1440662683);
    n = (n ^ (n >> 13)) * 1274126177u;
    return (float)(n & 0xFFFFFF) / (float)0xFFFFFF;
}

bool BusActive(const BusSegment& s) {
    return std::fabs(s.lightness) > 0.001f || std::fabs(s.contrast) > 0.001f || std::fabs(s.warmth) > 0.001f
        || std::fabs(s.tint) > 0.001f || std::fabs(s.saturation) > 0.001f || std::fabs(s.shadow) > 0.001f
        || s.grain > 0.001f || s.sharpen > 0.001f;
}

static float Lim11(float v) { return v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v); }

static BusSegment ClipGradeOf(const Clip& c) {
    BusSegment s;
    s.lightness = c.gradeLight;
    s.contrast = c.gradeContrast;
    s.warmth = c.gradeWarm;
    s.tint = c.gradeTint;
    s.saturation = c.gradeSat;
    s.shadow = c.gradeShadow;
    s.grain = c.gradeGrain;
    s.sharpen = c.gradeSharp;
    return s;
}

static void AddGrade(BusSegment& d, const BusSegment& s) {
    d.lightness = Lim11(d.lightness + s.lightness);
    d.contrast = Lim11(d.contrast + s.contrast);
    d.warmth = Lim11(d.warmth + s.warmth);
    d.tint = Lim11(d.tint + s.tint);
    d.saturation = Lim11(d.saturation + s.saturation);
    d.shadow = Lim11(d.shadow + s.shadow);
    d.grain = Clamp01(d.grain + s.grain);
    d.sharpen = Clamp01(d.sharpen + s.sharpen);
}

static bool SliderTyped(const char* label, float* v, float mn, float mx, const char* fmt);

static void DrawGradeSliders(float& light, float& contrast, float& warm, float& tint, float& sat, float& shadow, float& grain, float& sharp) {
    SliderTyped("Lightness", &light, -1.0f, 1.0f, "%.2f");
    SliderTyped("Contrast", &contrast, -1.0f, 1.0f, "%.2f");
    SliderTyped("Warmth", &warm, -1.0f, 1.0f, "%.2f");
    SliderTyped("Tint", &tint, -1.0f, 1.0f, "%.2f");
    SliderTyped("Saturation", &sat, -1.0f, 1.0f, "%.2f");
    SliderTyped("Shadow", &shadow, -1.0f, 1.0f, "%.2f");
    SliderTyped("Film grain", &grain, 0.0f, 1.0f, "%.2f");
    SliderTyped("Sharpen", &sharp, 0.0f, 1.0f, "%.2f");
}

const BusSegment* BusAt(float t) {
    const BusSegment* hit = nullptr;
    for (const auto& s : bus) {
        if (t >= s.start && t < s.start + s.duration) hit = &s;
    }
    return hit;
}

static void GradeRGB(float& r, float& g, float& b, const BusSegment& s, float noise) {
    float l = 0.299f * r + 0.587f * g + 0.114f * b;
    float sh = 1.0f - Clamp01(l / 0.5f);
    float lift = s.shadow * 0.35f * sh;
    r += lift; g += lift; b += lift;
    float ct = 1.0f + s.contrast * 1.35f;
    r = (r - 0.5f) * ct + 0.5f;
    g = (g - 0.5f) * ct + 0.5f;
    b = (b - 0.5f) * ct + 0.5f;
    r += s.lightness * 0.45f;
    g += s.lightness * 0.45f;
    b += s.lightness * 0.45f;
    l = 0.299f * r + 0.587f * g + 0.114f * b;
    float sat = 1.0f + s.saturation;
    r = l + (r - l) * sat;
    g = l + (g - l) * sat;
    b = l + (b - l) * sat;
    r += s.warmth * 0.18f;
    g += s.warmth * 0.05f;
    b -= s.warmth * 0.18f;
    g += s.tint * 0.16f;
    r -= s.tint * 0.08f;
    b -= s.tint * 0.08f;
    if (s.grain > 0.001f) {
        l = Clamp01(0.299f * r + 0.587f * g + 0.114f * b);
        float mid = 1.0f - std::fabs(l - 0.45f) * 1.7f;
        if (mid < 0.15f) mid = 0.15f;
        if (mid > 1.0f) mid = 1.0f;
        float n = (noise - 0.5f) * s.grain * 0.28f * mid;
        r += n; g += n; b += n;
    }
    r = Clamp01(r); g = Clamp01(g); b = Clamp01(b);
}

void GradeCanvas(uint8_t* px, int w, int h, const BusSegment& s, int frame) {
    if (!px || w <= 0 || h <= 0 || !BusActive(s)) return;
    std::vector<uint8_t> src;
    const uint8_t* in = px;
    if (s.sharpen > 0.01f) {
        src.assign(px, px + (size_t)w * (size_t)h * 4);
        in = src.data();
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            const uint8_t* p = in + ((size_t)y * (size_t)w + (size_t)x) * 4;
            float r = p[0] / 255.0f, g = p[1] / 255.0f, b = p[2] / 255.0f;
            if (s.sharpen > 0.01f && w > 2 && h > 2) {
                int xm = x > 0 ? x - 1 : x;
                int xp = x + 1 < w ? x + 1 : x;
                int ym = y > 0 ? y - 1 : y;
                int yp = y + 1 < h ? y + 1 : y;
                auto at = [&](int xx, int yy, int c) {
                    return in[((size_t)yy * (size_t)w + (size_t)xx) * 4 + c] / 255.0f;
                };
                float br = (at(xm, y, 0) + at(xp, y, 0) + at(x, ym, 0) + at(x, yp, 0)) * 0.25f;
                float bg = (at(xm, y, 1) + at(xp, y, 1) + at(x, ym, 1) + at(x, yp, 1)) * 0.25f;
                float bb = (at(xm, y, 2) + at(xp, y, 2) + at(x, ym, 2) + at(x, yp, 2)) * 0.25f;
                float k = s.sharpen * 1.6f;
                r += (r - br) * k;
                g += (g - bg) * k;
                b += (b - bb) * k;
            }
            GradeRGB(r, g, b, s, BusHash(x, y, frame));
            uint8_t* o = px + ((size_t)y * (size_t)w + (size_t)x) * 4;
            o[0] = (uint8_t)std::lround(r * 255.0f);
            o[1] = (uint8_t)std::lround(g * 255.0f);
            o[2] = (uint8_t)std::lround(b * 255.0f);
        }
    }
}

static void ChromaKey(float r, float g, float b, float sim, float soft, float spill, float& orr, float& og, float& ob, float& a) {
    float rb = std::max(r, b);
    float dom = g - rb;
    float t0 = 0.04f + sim * 0.50f;
    float t1 = t0 + 0.03f + soft * 0.40f;
    float k = 0.0f;
    if (dom >= t1) k = 1.0f;
    else if (dom > t0) k = (dom - t0) / (t1 - t0);
    float peak = std::max(r, std::max(g, b));
    float guard = 0.18f + (sim < 0.0f ? sim * 0.36f : 0.0f);
    if (guard < 0.0f) guard = 0.0f;
    if (peak > 0.82f && dom < guard) k = 0.0f;
    orr = r;
    og = g;
    ob = b;
    float excess = g - rb;
    if (excess > 0.0f) og = g - excess * spill;
    if (orr < 0) orr = 0; if (orr > 1) orr = 1;
    if (og < 0) og = 0; if (og > 1) og = 1;
    if (ob < 0) ob = 0; if (ob > 1) ob = 1;
    a = 1.0f - k;
}

static void BlendChromaPlaced(uint8_t* dst, int dw, int dh, const uint8_t* src, int sw, int sh,
                              float sim, float soft, float spill, float ox, float oy, float scale, float opacity,
                              float aspect, float rotDeg, float shade = 0.0f, float shadePx = 0.0f) {
    if (!dst || !src || sw < 1 || sh < 1 || scale <= 0.0f || dw < 1 || dh < 1) return;
    if (aspect < 0.05f) aspect = 0.05f;
    float cx = dw * 0.5f + ox * dw * 0.5f;
    float cy = dh * 0.5f + oy * dh * 0.5f;
    float hw = dw * 0.5f * scale * aspect;
    float hh = dh * 0.5f * scale;
    if (hw < 1.0f || hh < 1.0f) return;
    float rad = rotDeg * 0.01745329252f;
    float cs = std::cos(rad);
    float sn = std::sin(rad);
    if (shade > 0.012f && shadePx > 0.4f)
        PaintRectShadow(dst, dw, dh, cx, cy, hw, hh, rad, shade * opacity, shadePx * ((float)dh / 1080.0f), false);
    bool softEdge = std::fabs(rotDeg) > 0.4f;
    float aa = softEdge ? 1.25f : 0.0f;
    float ext = std::sqrt(hw * hw + hh * hh) + aa + 2.0f;
    int x0 = std::max(0, (int)std::floor(cx - ext));
    int y0 = std::max(0, (int)std::floor(cy - ext));
    int x1 = std::min(dw, (int)std::ceil(cx + ext));
    int y1 = std::min(dh, (int)std::ceil(cy + ext));
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            float dx = (x + 0.5f) - cx;
            float dy = (y + 0.5f) - cy;
            float lx = dx * cs + dy * sn;
            float ly = -dx * sn + dy * cs;
            if (std::fabs(lx) > hw + aa || std::fabs(ly) > hh + aa) continue;
            float cov = 1.0f;
            if (softEdge) {
                cov = SoftCover(std::min(hw - std::fabs(lx), hh - std::fabs(ly)), aa);
                if (cov <= 0.004f) continue;
            } else if (lx < -hw || lx > hw || ly < -hh || ly > hh) {
                continue;
            }
            float fx = (lx / (hw * 2.0f) + 0.5f) * (float)sw - 0.5f;
            float fy = (ly / (hh * 2.0f) + 0.5f) * (float)sh - 0.5f;
            if (fx < 0.0f) fx = 0.0f;
            if (fy < 0.0f) fy = 0.0f;
            if (fx > (float)sw - 1.001f) fx = (float)sw - 1.001f;
            if (fy > (float)sh - 1.001f) fy = (float)sh - 1.001f;
            int sx0 = (int)fx;
            int sy0 = (int)fy;
            if (sx0 < 0) sx0 = 0;
            if (sy0 < 0) sy0 = 0;
            if (sx0 >= sw) sx0 = sw - 1;
            if (sy0 >= sh) sy0 = sh - 1;
            int sx1 = sx0 + 1 < sw ? sx0 + 1 : sx0;
            int sy1 = sy0 + 1 < sh ? sy0 + 1 : sy0;
            float tx = fx - (float)sx0;
            float ty = fy - (float)sy0;
            auto at = [&](int sx, int sy) -> const uint8_t* {
                return src + ((size_t)sy * sw + sx) * 4;
            };
            const uint8_t* p00 = at(sx0, sy0);
            const uint8_t* p10 = at(sx1, sy0);
            const uint8_t* p01 = at(sx0, sy1);
            const uint8_t* p11 = at(sx1, sy1);
            float r = ((p00[0] * (1.0f - tx) + p10[0] * tx) * (1.0f - ty) + (p01[0] * (1.0f - tx) + p11[0] * tx) * ty) / 255.0f;
            float g = ((p00[1] * (1.0f - tx) + p10[1] * tx) * (1.0f - ty) + (p01[1] * (1.0f - tx) + p11[1] * tx) * ty) / 255.0f;
            float b = ((p00[2] * (1.0f - tx) + p10[2] * tx) * (1.0f - ty) + (p01[2] * (1.0f - tx) + p11[2] * tx) * ty) / 255.0f;
            float kr, kg, kb, a;
            ChromaKey(r, g, b, sim, soft, spill, kr, kg, kb, a);
            a *= opacity * cov;
            if (a < 0.004f) continue;
            uint8_t* d = dst + ((size_t)y * dw + x) * 4;
            float ia = 1.0f - a;
            d[0] = (uint8_t)std::lround(kr * a * 255.0f + d[0] * ia);
            d[1] = (uint8_t)std::lround(kg * a * 255.0f + d[1] * ia);
            d[2] = (uint8_t)std::lround(kb * a * 255.0f + d[2] * ia);
            d[3] = 255;
        }
    }
}

static int FindGsOnTrack(int track, float t) {
    int hit = -1;
    for (int i = 0; i < (int)clips.size(); i++) {
        if (clips[i].track != track) continue;
        if (t < clips[i].startTime || t >= clips[i].startTime + clips[i].duration) continue;
        hit = i;
    }
    return hit;
}

static int FindGsClip(float t) {
    return FindGsOnTrack(kGsTrack, t);
}

static int FindSub(float t) {
    int hit = -1;
    for (int i = 0; i < (int)subs.size(); i++) {
        if (t < subs[i].start || t >= subs[i].start + subs[i].duration) continue;
        hit = i;
    }
    return hit;
}

static unsigned DecodeUtf8(const char*& p) {
    const unsigned char c = (unsigned char)*p;
    if (c < 0x80) { p++; return c; }
    if ((c & 0xE0) == 0xC0 && p[1]) { unsigned u = ((c & 31) << 6) | (p[1] & 63); p += 2; return u; }
    if ((c & 0xF0) == 0xE0 && p[1] && p[2]) { unsigned u = ((c & 15) << 12) | ((p[1] & 63) << 6) | (p[2] & 63); p += 3; return u; }
    p++;
    return c;
}

static bool HasHebrew(const std::string& s) {
    const char* p = s.c_str();
    while (*p) {
        unsigned cp = DecodeUtf8(p);
        if (cp >= 0x0590 && cp <= 0x05FF) return true;
    }
    return false;
}

static void AppendUtf8(std::string& o, unsigned c) {
    if (c < 0x80) o.push_back((char)c);
    else if (c < 0x800) { o.push_back((char)(0xC0 | (c >> 6))); o.push_back((char)(0x80 | (c & 63))); }
    else { o.push_back((char)(0xE0 | (c >> 12))); o.push_back((char)(0x80 | ((c >> 6) & 63))); o.push_back((char)(0x80 | (c & 63))); }
}

static std::string ReverseUtf8(const std::string& s) {
    std::vector<unsigned> cps;
    const char* p = s.c_str();
    while (*p) cps.push_back(DecodeUtf8(p));
    std::string o;
    for (int i = (int)cps.size() - 1; i >= 0; --i) AppendUtf8(o, cps[i]);
    return o;
}

static int subBufChars = 0;
static bool subArmCursor = false;

static int Utf8CharLen(const char* p) {
    unsigned char c = (unsigned char)p[0];
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return p[1] ? 2 : 1;
    if ((c & 0xF0) == 0xE0) return (p[1] && p[2]) ? 3 : 1;
    return 1;
}

static void LoadSubEditor(const std::string& logical) {
    std::string shown = HasHebrew(logical) ? ReverseUtf8(logical) : logical;
    snprintf(subEditBuf, sizeof(subEditBuf), "%s", shown.c_str());
    subBufChars = (int)strlen(subEditBuf);
    subArmCursor = HasHebrew(shown);
}

static int SubInputCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag != ImGuiInputTextFlags_CallbackAlways) return 0;
    std::string s(data->Buf, data->BufTextLen);
    bool heb = HasHebrew(s);
    if (heb && subArmCursor) {
        data->CursorPos = 0;
        data->SelectionStart = 0;
        data->SelectionEnd = 0;
        subArmCursor = false;
    }
    if (heb && data->BufTextLen > subBufChars) {
        data->CursorPos = 0;
        data->SelectionStart = 0;
        data->SelectionEnd = 0;
    }
    if (heb && ImGui::IsKeyPressed(ImGuiKey_Backspace) && data->CursorPos == 0 && data->BufTextLen > 0) {
        int n = Utf8CharLen(data->Buf);
        if (n > data->BufTextLen) n = data->BufTextLen;
        data->DeleteChars(0, n);
    }
    subBufChars = data->BufTextLen;
    return 0;
}

static int TitleInputCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag != ImGuiInputTextFlags_CallbackAlways) return 0;
    int field = (int)(intptr_t)data->UserData;
    if (field < 0 || field > 1) field = 0;
    std::string s(data->Buf, data->BufTextLen);
    bool heb = HasHebrew(s);
    if (heb && titleArm[field]) {
        data->CursorPos = 0;
        data->SelectionStart = 0;
        data->SelectionEnd = 0;
        titleArm[field] = false;
    }
    if (heb && data->BufTextLen > titleBufChars[field]) {
        data->CursorPos = 0;
        data->SelectionStart = 0;
        data->SelectionEnd = 0;
    }
    if (heb && ImGui::IsKeyPressed(ImGuiKey_Backspace) && data->CursorPos == 0 && data->BufTextLen > 0) {
        int n = Utf8CharLen(data->Buf);
        if (n > data->BufTextLen) n = data->BufTextLen;
        data->DeleteChars(0, n);
    }
    titleBufChars[field] = data->BufTextLen;
    return 0;
}

static void LoadTitleField(int field, const std::string& logical) {
    if (field < 0 || field > 1) return;
    std::string shown = HasHebrew(logical) ? ReverseUtf8(logical) : logical;
    snprintf(titleBuf[field], sizeof(titleBuf[field]), "%s", shown.c_str());
    titleBufChars[field] = (int)strlen(titleBuf[field]);
    titleArm[field] = HasHebrew(shown);
}

static bool RectHit(const ImVec4& r, const ImVec2& m) {
    return r.z > r.x && m.x >= r.x && m.y >= r.y && m.x <= r.z && m.y <= r.w;
}

static bool ClickOutsidePanels() {
    if (openedPanelThisFrame) return false;
    if (!ImGui::IsMouseClicked(0) && !ImGui::IsMouseClicked(1)) return false;
    if (ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopup)) return false;
    ImVec2 m = ImGui::GetMousePos();
    if (previewCinema && RectHit(cinemaRect, m)) return false;
    if (busGradeOpen && RectHit(busPanelRect, m)) return false;
    if (gsPanelOpen && RectHit(gsPanelRect, m)) return false;
    if (xformOpen && RectHit(xformRect, m)) return false;
    if (xformOpen && m.x >= previewPanelMin.x && m.y >= previewPanelMin.y && m.x <= previewPanelMax.x && m.y <= previewPanelMax.y) return false;
    if (subEditorOpen && RectHit(subPanelRect, m)) return false;
    if (subStyleOpen && RectHit(subStyleRect, m)) return false;
    if (titleEditorOpen && RectHit(titlePanelRect, m)) return false;
    if (animOpen && RectHit(animPanelRect, m)) return false;
    if (mediaPanelOpen && RectHit(mediaPanelRect, m)) return false;
    if (audioPanelOpen && RectHit(audioPanelRect, m)) return false;
    if (floatMediaOpen && RectHit(floatMediaRect, m)) return false;
    if (colorOpen && RectHit(colorRect, m)) return false;
    if (ovPanelOpen && RectHit(ovPanelRect, m)) return false;
    if (clipFxOpen && RectHit(clipFxRect, m)) return false;
    if (rampOpen && RectHit(rampRect, m)) return false;
    if (maskOpen && RectHit(maskRect, m)) return false;
    if (maskOpen && m.x >= previewPanelMin.x && m.y >= previewPanelMin.y && m.x <= previewPanelMax.x && m.y <= previewPanelMax.y) return false;
    return true;
}

static bool SliderTyped(const char* label, float* v, float mn, float mx, const char* fmt) {
    ImGui::PushID(label);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(118.0f);
    ImGui::SetNextItemWidth(150.0f);
    bool changed = ImGui::SliderFloat("##s", v, mn, mx, fmt);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(72.0f);
    changed |= ImGui::InputFloat("##n", v, 0.0f, 0.0f, fmt);
    if (*v < mn) *v = mn;
    if (*v > mx) *v = mx;
    ImGui::PopID();
    return changed;
}

static bool FxSlider(OverlayFx& o, const char* label, float* v, int channel, float mn, float mx, const char* fmt) {
    float before = *v;
    bool changed = SliderTyped(label, v, mn, mx, fmt);
    if (changed && o.rec && isPlaying) OverlayWrite(o, channel, before, *v, currentTime);
    return changed;
}

static void DrawBlurGraph(float* k);

static void DrawFxKnobs(OverlayFx& o) {
    ImGui::TextUnformatted(OverlayKindName(o.kind));
    ImGui::Separator();
    FxSlider(o, "X", &o.x, 0, -1.0f, 1.0f, "%.2f");
    FxSlider(o, "Y", &o.y, 1, -1.0f, 1.0f, "%.2f");
    FxSlider(o, "Size", &o.scale, 2, 0.15f, 4.0f, "%.2f");
    if (o.kind == 26 || o.kind == 27) {
        FxSlider(o, "Direction", &o.rot, 3, -180.0f, 180.0f, "%.1f");
        FxSlider(o, "Strength", &o.amount, 4, 0.0f, 1.0f, "%.2f");
    } else if (o.kind == 28) {
        FxSlider(o, "Strength", &o.amount, 4, 0.0f, 1.0f, "%.2f");
    } else {
        FxSlider(o, "Rotate", &o.rot, 3, -180.0f, 180.0f, "%.1f");
        FxSlider(o, "Amount", &o.amount, 4, 0.0f, 1.0f, "%.2f");
    }
    FxSlider(o, "Opacity", &o.opacity, 5, 0.0f, 1.0f, "%.2f");
    if (o.kind == 26) {
        SliderTyped("Shutter", &o.knob[0], 0.05f, 1.0f, "%.2f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("How long the trail is");
        SliderTyped("Falloff", &o.knob[1], 0.0f, 1.0f, "%.2f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Soft edge of the trail");
    }
    if (o.kind == 27) DrawBlurGraph(o.knob);
    if (o.kind == 28) {
        SliderTyped("Radius", &o.knob[0], 0.05f, 1.0f, "%.2f");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("How wide the sharpen reaches");
    }
    if (o.kind == 1) {
        int cw = o.dir < 0 ? 1 : 0;
        int prev = o.dir;
        if (ImGui::Combo("Direction", &cw, "Clockwise\0Counter-clockwise\0")) {
            o.dir = cw == 0 ? 1 : -1;
            if (o.rec && isPlaying) OverlayWrite(o, 6, (float)prev, (float)o.dir, currentTime);
        }
    }
    if (o.kind == 11) {
        int axis = o.dir < 0 ? 1 : 0;
        int prev = o.dir;
        if (ImGui::Combo("Axis", &axis, "Horizontal\0Vertical\0")) {
            o.dir = axis == 0 ? 1 : -1;
            if (o.rec && isPlaying) OverlayWrite(o, 6, (float)prev, (float)o.dir, currentTime);
        }
    }
}

static void DrawPictureControls(Clip& c) {
    SliderTyped("Position X", &c.gsX, -2.0f, 2.0f, "%.2f");
    SliderTyped("Position Y", &c.gsY, -2.0f, 2.0f, "%.2f");
    if (SliderTyped("Size", &c.gsScale, 0.05f, 4.0f, "%.2f")) c.gsFit = 2;
    if (SliderTyped("Aspect", &c.gsAspect, 0.25f, 4.0f, "%.2f")) c.gsFit = 2;
    SliderTyped("Rotate", &c.gsRot, -180.0f, 180.0f, "%.1f");
    SliderTyped("Shadow", &c.gsShade, 0.0f, 1.0f, "%.2f");
    SliderTyped("Thickness", &c.gsShadeSize, 0.0f, 80.0f, "%.0f");
}

static void DrawBlurGraph(float* k) {
    ImGui::TextUnformatted("Change");
    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImVec2 size(240.0f, 78.0f);
    ImGui::InvisibleButton("##blurgraph", size);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 a = origin;
    ImVec2 b(origin.x + size.x, origin.y + size.y);
    dl->AddRectFilled(a, b, IM_COL32(14, 16, 22, 255), 3.0f);
    dl->AddRect(a, b, IM_COL32(70, 78, 96, 255), 3.0f);
    ImVec2 pts[4];
    for (int i = 0; i < 4; i++) {
        float u = (float)i / 3.0f;
        float v = k[i] < 0 ? 0 : (k[i] > 1 ? 1 : k[i]);
        pts[i] = ImVec2(a.x + 8.0f + u * (size.x - 16.0f), b.y - 8.0f - v * (size.y - 16.0f));
    }
    dl->AddPolyline(pts, 4, IM_COL32(120, 186, 255, 255), 0, 2.0f);
    ImVec2 mouse = ImGui::GetIO().MousePos;
    static int drag = -1;
    if (ImGui::IsItemActivated()) {
        drag = 0;
        float best = 1.0e9f;
        for (int i = 0; i < 4; i++) {
            float dx = mouse.x - pts[i].x;
            float dy = mouse.y - pts[i].y;
            float d2 = dx * dx + dy * dy;
            if (d2 < best) { best = d2; drag = i; }
        }
    }
    if (drag >= 0 && ImGui::IsItemActive()) {
        float v = (b.y - 8.0f - mouse.y) / (size.y - 16.0f);
        if (v < 0) v = 0;
        if (v > 1) v = 1;
        k[drag] = v;
    }
    if (!ImGui::IsItemActive()) drag = -1;
    for (int i = 0; i < 4; i++) dl->AddCircleFilled(pts[i], 4.5f, IM_COL32(230, 236, 245, 255));
    const char* labs[4] = {"Start", "Early", "Late", "End"};
    for (int i = 0; i < 4; i++) SliderTyped(labs[i], &k[i], 0.0f, 1.0f, "%.2f");
}

static void PlaceAtCursor() {
    ImVec2 m = ImGui::GetMousePos();
    ImGuiIO& pio = ImGui::GetIO();
    if (m.x > pio.DisplaySize.x - 360.0f) m.x = pio.DisplaySize.x - 360.0f;
    if (m.y > pio.DisplaySize.y - 280.0f) m.y = pio.DisplaySize.y - 280.0f;
    if (m.x < 8.0f) m.x = 8.0f;
    if (m.y < 8.0f) m.y = 8.0f;
    ImGui::SetNextWindowPos(m, ImGuiCond_Appearing);
    ImGui::SetNextWindowFocus();
    ImGui::SetNextWindowBgAlpha(0.98f);
}

static void PlacePanel(float xShift) {
    float x = previewPanelMax.x - 16.0f - xShift;
    float y = previewPanelMin.y + 36.0f;
    if (x < 280.0f) x = 280.0f;
    if (y < 36.0f) y = 36.0f;
    ImGui::SetNextWindowPos(ImVec2(x, y), ImGuiCond_Appearing, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.98f);
}

static bool TransportButton(const char* id, int kind) {
    ImGui::PushID(id);
    bool pressed = ImGui::Button("##t", ImVec2(40.0f, 36.0f));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 a = ImGui::GetItemRectMin();
    ImVec2 b = ImGui::GetItemRectMax();
    float cx = (a.x + b.x) * 0.5f;
    float cy = (a.y + b.y) * 0.5f;
    ImU32 col = IM_COL32(245, 245, 245, 255);
    if (kind == 0) {
        dl->AddTriangleFilled(ImVec2(cx - 6.0f, cy - 8.0f), ImVec2(cx - 6.0f, cy + 8.0f), ImVec2(cx + 9.0f, cy), col);
    } else if (kind == 1) {
        dl->AddRectFilled(ImVec2(cx - 7.0f, cy - 8.0f), ImVec2(cx - 2.5f, cy + 8.0f), col);
        dl->AddRectFilled(ImVec2(cx + 2.5f, cy - 8.0f), ImVec2(cx + 7.0f, cy + 8.0f), col);
    } else if (kind == 2) {
        dl->AddRectFilled(ImVec2(cx - 7.0f, cy - 7.0f), ImVec2(cx + 7.0f, cy + 7.0f), col);
    } else if (kind == 3) {
        dl->AddRectFilled(ImVec2(cx - 12.0f, cy - 8.0f), ImVec2(cx - 8.2f, cy + 8.0f), col);
        dl->AddTriangleFilled(ImVec2(cx - 7.2f, cy), ImVec2(cx + 0.4f, cy - 7.4f), ImVec2(cx + 0.4f, cy + 7.4f), col);
        dl->AddTriangleFilled(ImVec2(cx + 1.6f, cy), ImVec2(cx + 11.0f, cy - 7.4f), ImVec2(cx + 11.0f, cy + 7.4f), col);
    } else {
        ImVec2 c(cx + 0.4f, cy + 1.2f);
        const float rad = 7.4f;
        dl->PathArcTo(c, rad, 0.85f, 5.45f, 24);
        dl->PathStroke(col, 0, 2.7f);
        float tipx = c.x + std::cos(0.85f) * rad;
        float tipy = c.y + std::sin(0.85f) * rad;
        dl->AddTriangleFilled(ImVec2(tipx - 7.2f, tipy + 0.4f), ImVec2(tipx + 1.4f, tipy - 5.2f), ImVec2(tipx + 2.2f, tipy + 4.6f), col);
    }
    ImGui::PopID();
    return pressed;
}

static void DrawCornerArrows(ImDrawList* dl, ImVec2 a, ImVec2 b, bool inward) {
    if (!dl) return;
    float cx = (a.x + b.x) * 0.5f;
    float cy = (a.y + b.y) * 0.5f;
    ImU32 col = IM_COL32(245, 245, 245, 255);
    const float dir[4][2] = {{-1.0f, -1.0f}, {1.0f, -1.0f}, {-1.0f, 1.0f}, {1.0f, 1.0f}};
    for (int i = 0; i < 4; i++) {
        float ux = dir[i][0] * 0.7071f;
        float uy = dir[i][1] * 0.7071f;
        float x0 = cx + ux * (inward ? 9.0f : 2.6f);
        float y0 = cy + uy * (inward ? 9.0f : 2.6f);
        float x1 = cx + ux * (inward ? 2.8f : 9.2f);
        float y1 = cy + uy * (inward ? 2.8f : 9.2f);
        dl->AddLine(ImVec2(x0, y0), ImVec2(x1, y1), col, 1.7f);
        float hx = -uy;
        float hy = ux;
        float bx = x1 - ux * 3.6f;
        float by = y1 - uy * 3.6f;
        dl->AddLine(ImVec2(x1, y1), ImVec2(bx + hx * 2.4f, by + hy * 2.4f), col, 1.7f);
        dl->AddLine(ImVec2(x1, y1), ImVec2(bx - hx * 2.4f, by - hy * 2.4f), col, 1.7f);
    }
}

static bool PreviewSizeButton(const char* id, bool inward) {
    ImGui::PushID(id);
    bool pressed = ImGui::Button("##z", ImVec2(40.0f, 36.0f));
    DrawCornerArrows(ImGui::GetWindowDrawList(), ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), inward);
    ImGui::PopID();
    return pressed;
}

static void DrawPlaybackButtons() {
    if (TransportButton("tostart", 3)) {
#ifdef HAVE_FFMPEG
        SetPlaying(false);
        ResetAudioSync();
        if (player) player->lastPts = -1;
#else
        isPlaying = false;
#endif
        currentTime = 0;
        shownLocal = -1000.0f;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("To start");
    ImGui::SameLine();
    if (TransportButton("play", 0)) {
#ifdef HAVE_FFMPEG
        SetPlaying(true);
#else
        isPlaying = true;
#endif
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Play");
    ImGui::SameLine();
    if (TransportButton("pause", 1)) {
#ifdef HAVE_FFMPEG
        SetPlaying(false);
#else
        isPlaying = false;
#endif
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Pause");
    ImGui::SameLine();
    if (TransportButton("stop", 2)) {
#ifdef HAVE_FFMPEG
        SetPlaying(false);
#else
        isPlaying = false;
#endif
        currentTime = 0;
        shownLocal = -1000.0f;
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Stop");
    ImGui::SameLine();
    bool repeatLit = repeatOn;
    if (repeatLit) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.78f, 0.32f, 0.10f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.88f, 0.40f, 0.14f, 1.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.62f, 0.22f, 0.06f, 1.0f));
    }
    if (TransportButton("repeat", 4)) repeatOn = !repeatOn;
    if (repeatLit) ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(repeatOn ? "Repeat on" : "Repeat");
    ImGui::SameLine();
    {
        int total = (int)currentTime;
        int ms = (int)((currentTime - (float)total) * 100.0f);
        if (ms > 99) ms = 99;
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%02d:%02d.%02d", total / 60, total % 60, ms);
    }
}

static int WordsPerCue() {
    if (exAspect == 1) return 6;
    if (exAspect == 2) return 8;
    if (exAspect == 4) return 7;
    if (exAspect == 3) return 10;
    return 14;
}

static void SplitLongSubs() {
    int budget = WordsPerCue();
    if (budget < 1) budget = 1;
    std::vector<Subtitle> out;
    out.reserve(subs.size());
    for (const Subtitle& s : subs) {
        std::vector<std::string> words;
        std::string word;
        for (char ch : s.text) {
            if (ch == ' ' || ch == '\n' || ch == '\r' || ch == '\t') {
                if (!word.empty()) { words.push_back(word); word.clear(); }
            } else word.push_back(ch);
        }
        if (!word.empty()) words.push_back(word);
        if ((int)words.size() <= budget) { out.push_back(s); continue; }
        float t = s.start;
        float total = std::max(0.25f, s.duration);
        int used = 0;
        while (used < (int)words.size()) {
            int n = std::min(budget, (int)words.size() - used);
            std::string text;
            for (int i = 0; i < n; i++) {
                if (!text.empty()) text += " ";
                text += words[used + i];
            }
            float d = total * (float)n / (float)words.size();
            if (used + n >= (int)words.size()) d = std::max(0.2f, s.start + s.duration - t);
            Subtitle bit = s;
            bit.start = t;
            bit.duration = std::max(0.2f, d);
            bit.text = text;
            out.push_back(bit);
            t += bit.duration;
            used += n;
        }
    }
    subs.swap(out);
}

static float AspectValue(int aspect) {
    if (aspect == 1) return 9.0f / 16.0f;
    if (aspect == 2) return 1.0f;
    if (aspect == 3) return 4.0f / 3.0f;
    if (aspect == 4) return 3.0f / 4.0f;
    return 16.0f / 9.0f;
}

static bool IsImportedStill(const Clip& c) {
    if (c.mediaId < 0 || c.mediaId >= (int)media.size()) return false;
    const MediaItem& m = media[c.mediaId];
    return m.type == "image" && !IsSolidPath(m.path);
}

static float StillAspect(const Clip& c) {
    const MediaItem& m = media[c.mediaId];
    if (m.aspect > 0.05f) return m.aspect;
    if (m.thumbW > 0 && m.thumbH > 0) return (float)m.thumbW / (float)m.thumbH;
    return 0.0f;
}

static void GsContainPair(float imageAspect, float& aspect, float& scale) {
    float frame = AspectValue(exAspect);
    if (!(frame > 0.05f)) frame = 16.0f / 9.0f;
    float rel = imageAspect / frame;
    if (rel < 0.25f) rel = 0.25f;
    if (rel > 4.0f) rel = 4.0f;
    aspect = rel;
    scale = (rel > 1.0f) ? (1.0f / rel) : 1.0f;
}

static void ContainGsImage(Clip& c) {
    if (!IsImportedStill(c)) return;
    float image = StillAspect(c);
    if (!(image > 0.05f)) return;
    GsContainPair(image, c.gsAspect, c.gsScale);
    c.gsFit = 1;
}

static bool GsScaleIdentity(const Clip& c) {
    return std::fabs(c.gsScale - 1.0f) < 0.02f && std::fabs(c.gsAspect - 1.0f) < 0.02f;
}

static bool GsStillAutoContain(const Clip& c) {
    if (!IsImportedStill(c)) return false;
    float image = StillAspect(c);
    if (!(image > 0.05f)) return false;
    float aspect = 1.0f, scale = 1.0f;
    GsContainPair(image, aspect, scale);
    return std::fabs(c.gsAspect - aspect) < 0.02f && std::fabs(c.gsScale - scale) < 0.02f;
}

static void ReleaseGsImageContain(Clip& c) {
    if (!GsStillAutoContain(c)) return;
    c.gsScale = 1.0f;
    c.gsAspect = 1.0f;
    c.gsFit = 0;
}

static void RefitAutoGsImages() {
    for (Clip& c : clips)
        if (IsGsTrack(c.track) && c.gsFit == 1) ContainGsImage(c);
}

static void BakeLoadedGsImages() {
    for (Clip& c : clips) {
        if (!IsGsTrack(c.track) || !IsImportedStill(c) || c.gsFit == 2) continue;
        if (c.gsFit == 1 || GsScaleIdentity(c)) ContainGsImage(c);
    }
}

static int PictureSlot(int track) {
    if (track == kGsTrack) return 0;
    if (track >= kExtraGs0 && track < kExtraGs0 + gExtraGs) return 1 + (track - kExtraGs0);
    if (track >= 0 && track <= 2) return 1 + gExtraGs + track;
    return -1;
}

static int SlotToPicture(int slot) {
    if (slot < 0) return -1;
    if (slot == 0) return kGsTrack;
    if (slot <= gExtraGs) return kExtraGs0 + (slot - 1);
    int v = slot - 1 - gExtraGs;
    if (v >= 0 && v <= 2) return v;
    return -1;
}

static int AudioSlot(int track) {
    if (track >= 3 && track <= 5) return track - 3;
    if (track >= kExtraAudio0 && track < kExtraAudio0 + gExtraAudio) return 3 + (track - kExtraAudio0);
    return -1;
}

static int SlotToAudio(int slot) {
    if (slot >= 0 && slot <= 2) return slot + 3;
    if (slot >= 3 && slot < 3 + gExtraAudio) return kExtraAudio0 + (slot - 3);
    return -1;
}

static void MoveClipTrack(int idx, int dest) {
    if (idx < 0 || idx >= (int)clips.size() || dest < 0) return;
    Clip& c = clips[idx];
    if (c.track == dest) return;
    int prev = c.track;
    c.track = dest;
    bool onto = IsGsTrack(dest);
    bool left = IsGsTrack(prev);
    if (onto && !left) {
        if (c.gsFit != 2 && GsScaleIdentity(c)) ContainGsImage(c);
    } else if (left && !onto) {
        ReleaseGsImageContain(c);
    }
}

static int ShiftedTrack(int track, int delta) {
    int pic = PictureSlot(track);
    if (pic >= 0) return SlotToPicture(pic + delta);
    int aud = AudioSlot(track);
    if (aud >= 0) return SlotToAudio(aud + delta);
    return -1;
}

static void NudgeSelectionChannel(int dir) {
    if (dir == 0) return;
    struct Move { int idx; int dest; };
    std::vector<Move> moves;
    for (int i : selection) {
        if (i < 0 || i >= (int)clips.size()) continue;
        int dest = ShiftedTrack(clips[i].track, dir);
        if (dest >= 0 && dest != clips[i].track) moves.push_back({i, dest});
    }
    for (const auto& m : moves) MoveClipTrack(m.idx, m.dest);
}

static void FollowLeaderChannel(int leader, int prevTrack) {
    if (leader < 0 || leader >= (int)clips.size()) return;
    int now = clips[leader].track;
    if (now == prevTrack) return;
    int delta = 0;
    int ps = PictureSlot(prevTrack), ns = PictureSlot(now);
    if (ps >= 0 && ns >= 0) delta = ns - ps;
    else if (AudioSlot(prevTrack) >= 0 && AudioSlot(now) >= 0) delta = AudioSlot(now) - AudioSlot(prevTrack);
    else return;
    if (delta == 0) return;
    struct Move { int idx; int dest; };
    std::vector<Move> moves;
    for (int i : selection) {
        if (i == leader || i < 0 || i >= (int)clips.size()) continue;
        int dest = ShiftedTrack(clips[i].track, delta);
        if (dest >= 0 && dest != clips[i].track) moves.push_back({i, dest});
    }
    for (const auto& m : moves) MoveClipTrack(m.idx, m.dest);
}

static bool ClipCoversFrame(const Clip& c, float picAspect, float effectScale) {
    if (std::fabs(c.gsX) > 0.002f || std::fabs(c.gsY) > 0.002f || std::fabs(c.gsRot) > 0.4f) return false;
    float frameAspect = AspectValue(exAspect);
    if (!(picAspect > 0.05f)) picAspect = frameAspect;
    float lw = 1.0f, lh = 1.0f;
    if (picAspect > frameAspect) lh = frameAspect / picAspect;
    else lw = picAspect / frameAspect;
    float sc = c.gsScale * (effectScale < 0.05f ? 1.0f : effectScale);
    float asp = c.gsAspect < 0.05f ? 1.0f : c.gsAspect;
    lw *= sc * asp;
    lh *= sc;
    return lw >= 0.995f && lh >= 0.995f;
}

static float ClipPixelAspect(int clip) {
    if (clip < 0 || clip >= (int)clips.size()) return 16.0f / 9.0f;
    if (playingClip == clip && player && player->width > 0 && player->height > 0)
        return (float)player->width / (float)player->height;
    if (playingClipB == clip && playerB && playerB->width > 0 && playerB->height > 0)
        return (float)playerB->width / (float)playerB->height;
    if (playingClipUnder == clip && playerUnder && playerUnder->width > 0 && playerUnder->height > 0)
        return (float)playerUnder->width / (float)playerUnder->height;
    int mid = clips[clip].mediaId;
    if (mid >= 0 && mid < (int)media.size() && media[mid].aspect > 0.05f) return media[mid].aspect;
    return 16.0f / 9.0f;
}

static bool ClipLeavesGap(int clip, float effectScale) {
    if (clip < 0 || clip >= (int)clips.size()) return true;
    return !ClipCoversFrame(clips[clip], ClipPixelAspect(clip), effectScale);
}

static bool ClipUsesPngAlpha(const Clip& c) {
    if (c.mediaId < 0 || c.mediaId >= (int)media.size()) return false;
    const MediaItem& m = media[c.mediaId];
    if (m.type != "image" || IsSolidPath(m.path)) return false;
    return PathIsPng(m.path);
}

static bool FrontLeavesGaps(int top, int partner, int plate, int drive, float t, int* bg, int& nb) {
    nb = 0;
    if (top < 0 || top >= (int)clips.size()) return false;
    for (int tr = 2; tr >= 0; --tr) {
        int c = -1;
        for (int i = 0; i < (int)clips.size(); i++) {
            if (clips[i].track != tr) continue;
            if (t < clips[i].startTime || t >= clips[i].startTime + clips[i].duration) continue;
            c = i;
        }
        if (c < 0 || c == top || c == partner || c == plate || c == drive) continue;
        if (nb < 2) bg[nb++] = c;
    }
    if (nb == 0) return false;
    if (!clips[top].masks.empty()) return true;
    if (ClipUsesPngAlpha(clips[top])) return true;
    float topLocal = t - clips[top].startTime;
    auto motionGap = [&](int idx) {
        if (idx < 0 || idx >= (int)clips.size() || clips[idx].anim < 0) return false;
        const Clip& c = clips[idx];
        Motion m = MotionAt(c.anim, c.animDir, c.animSpeed, c.animOut, c.animZoom, c.animSpin, t - c.startTime, c.duration, c.animZoom0, c.animIn);
        if (m.alpha < 0.98f) return true;
        if (m.scale < 0.99f || m.scale > 1.02f) return true;
        if (m.aspect < 0.98f) return true;
        if (std::fabs(m.ox) > 0.004f || std::fabs(m.oy) > 0.004f || std::fabs(m.rot) > 0.4f) return true;
        return false;
    };
    if (OpacityAt(clips[top], topLocal) < 0.98f) return true;
    if (motionGap(top)) return true;
    if (partner >= 0) {
        int a = -1, b = -1;
        float prog = 0;
        std::string id;
        if (TransitionForClip(top, t, a, b, prog, id)) {
            FxLook look;
            FxEvaluate(id.c_str(), prog, look);
            return ClipLeavesGap(a, look.scaleA) || ClipLeavesGap(b, look.scaleB)
                || ClipLeavesGap(a, 1.0f) || ClipLeavesGap(b, 1.0f)
                || motionGap(a) || motionGap(b);
        }
    }
    return ClipLeavesGap(top, 1.0f);
}

static void FitAspectBox(ImVec2 p0, ImVec2 p1, float aspect, ImVec2& a, ImVec2& b) {
    float areaW = std::max(1.0f, p1.x - p0.x);
    float areaH = std::max(1.0f, p1.y - p0.y);
    float areaAspect = areaW / areaH;
    a = p0;
    b = p1;
    if (aspect > areaAspect) {
        float h = areaW / aspect;
        float off = (areaH - h) * 0.5f;
        a.y += off;
        b.y -= off;
    } else {
        float w = areaH * aspect;
        float off = (areaW - w) * 0.5f;
        a.x += off;
        b.x -= off;
    }
}

static void SeekShown(float t) {
    if (t < 0) t = 0;
    if (std::fabs(t - currentTime) <= 0.0001f) return;
    currentTime = t;
    shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
    ResetAudioSync();
    if (player) player->lastPts = -1;
#endif
}

static void DrawCinemaPreview() {
    if (!previewCinema) {
        previewScrub = false;
        cinemaRect = ImVec4(0, 0, 0, 0);
        return;
    }
    ImGuiIO& dio = ImGui::GetIO();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape) && !dio.WantTextInput) {
        previewCinema = false;
        previewScrub = false;
        cinemaRect = ImVec4(0, 0, 0, 0);
        return;
    }
    ImGuiWindowFlags dimFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoInputs
        | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(dio.DisplaySize);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0.78f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::Begin("##previewdim", nullptr, dimFlags);
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    float side = dio.DisplaySize.x * 0.10f;
    float top = std::max(28.0f, dio.DisplaySize.y * 0.045f);
    if (side < 24.0f) side = 24.0f;
    ImVec2 pos(side, top);
    ImVec2 sz(std::max(320.0f, dio.DisplaySize.x - side * 2.0f), std::max(240.0f, dio.DisplaySize.y - top * 2.0f));
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(sz, ImGuiCond_Always);
    ImGui::SetNextWindowFocus();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.07f, 0.07f, 0.08f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16, 14));
    ImGuiWindowFlags stageFlags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
        | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse;
    ImGui::Begin("##previewstage", nullptr, stageFlags);
    ImVec2 w0 = ImGui::GetWindowPos();
    ImVec2 ws = ImGui::GetWindowSize();
    cinemaRect = ImVec4(w0.x, w0.y, w0.x + ws.x, w0.y + ws.y);
    ImVec2 origin = ImGui::GetCursorScreenPos();
    float innerW = std::max(10.0f, ImGui::GetContentRegionAvail().x);
    float innerH = std::max(10.0f, ImGui::GetContentRegionAvail().y);
    const float headerH = 40.0f;
    const float controlsH = 40.0f;
    const float scrubH = 28.0f;
    const float gap = 6.0f;
    float footerH = controlsH + scrubH + gap * 2.0f;
    float picH = innerH - headerH - footerH;
    if (picH < 48.0f) picH = 48.0f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(ImVec2(w0.x, w0.y), ImVec2(w0.x + ws.x, origin.y + headerH), IM_COL32(22, 22, 26, 255));
    ImGui::SetCursorScreenPos(ImVec2(origin.x + innerW - 96.0f, origin.y));
    bool closeNow = ImGui::Button("Close", ImVec2(96.0f, 32.0f));
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Close large preview");
    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + headerH));
    ImGui::InvisibleButton("stage", ImVec2(innerW, picH));
    ImVec2 p0 = ImGui::GetItemRectMin();
    ImVec2 p1 = ImGui::GetItemRectMax();
    dl->AddRectFilled(p0, p1, IM_COL32(0, 0, 0, 255));
    previewMin = p0;
    previewMax = p1;
    FitAspectBox(p0, p1, AspectValue(exAspect), previewFrameMin, previewFrameMax);
    previewFrameValid = true;
    dl->AddRect(previewFrameMin, previewFrameMax, IM_COL32(230, 230, 230, 255), 0.0f, 0, 2.0f);
    if (previewStatus == "No video")
        dl->AddText(ImVec2(p0.x + 12, p0.y + 12), IM_COL32(140, 140, 140, 255), "No video on timeline");
    float controlsY = origin.y + headerH + picH + gap;
    ImGui::SetCursorScreenPos(ImVec2(origin.x, controlsY));
    {
        float buttonsW = 40.0f * 5.0f + ImGui::GetStyle().ItemSpacing.x * 4.0f + 86.0f;
        float left = (innerW - buttonsW) * 0.5f;
        if (left < 0.0f) left = 0.0f;
        ImGui::SetCursorScreenPos(ImVec2(origin.x + left, controlsY));
    }
    DrawPlaybackButtons();
    float scrubY = controlsY + controlsH + gap;
    ImGui::SetCursorScreenPos(ImVec2(origin.x, scrubY));
    float span = 8.0f;
    for (const auto& c : clips) span = std::max(span, c.startTime + c.duration);
    for (const auto& b : bus) span = std::max(span, b.start + b.duration);
    for (const auto& s : subs) span = std::max(span, s.start + s.duration);
    for (const auto& t : titles) span = std::max(span, t.start + t.duration);
    for (const auto& o : gOverlays) span = std::max(span, o.start + o.duration);
    if (currentTime + 0.5f > span) span = currentTime + 0.5f;
    ImGui::InvisibleButton("##cinescrub", ImVec2(innerW, scrubH));
    ImVec2 s0 = ImGui::GetItemRectMin();
    ImVec2 s1 = ImGui::GetItemRectMax();
    cinemaScrub0 = s0;
    cinemaScrub1 = s1;
    cinemaSpan = span;
    bool inScrub = ImGui::IsMouseHoveringRect(s0, s1, false);
    if (inScrub && ImGui::IsMouseClicked(0)) previewScrub = true;
    if (previewScrub && ImGui::IsMouseDown(0)) {
        float u = (ImGui::GetMousePos().x - s0.x) / std::max(1.0f, s1.x - s0.x);
        if (u < 0) u = 0;
        if (u > 1) u = 1;
        SeekShown(u * span);
    } else if (!ImGui::IsMouseDown(0)) {
        previewScrub = false;
    }
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    float u = currentTime / span;
    if (u < 0) u = 0;
    if (u > 1) u = 1;
    float px = s0.x + u * (s1.x - s0.x);
    float midy = (s0.y + s1.y) * 0.5f;
    dl->AddRectFilled(ImVec2(s0.x, midy - 3.0f), ImVec2(s1.x, midy + 3.0f), IM_COL32(42, 42, 48, 255), 3.0f);
    dl->AddRectFilled(ImVec2(s0.x, midy - 3.0f), ImVec2(px, midy + 3.0f), IM_COL32(226, 226, 230, 255), 3.0f);
    dl->AddCircleFilled(ImVec2(px, midy), 7.0f, IM_COL32(255, 255, 255, 255));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
        int total = (int)currentTime;
        int ms = (int)((currentTime - (float)total) * 100.0f);
        if (ms > 99) ms = 99;
        char tip[32];
        snprintf(tip, sizeof(tip), "%02d:%02d.%02d", total / 60, total % 60, ms);
        ImGui::SetTooltip("%s", tip);
    }
    ImGui::End();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
    if (closeNow || (ImGui::GetFrameCount() != cinemaArm && ImGui::IsMouseClicked(0) && !RectHit(cinemaRect, ImGui::GetMousePos()))) {
        previewCinema = false;
        previewScrub = false;
        cinemaRect = ImVec4(0, 0, 0, 0);
    }
}

static void DrawThumb(ImDrawList* dl, ImVec2 p0, ImVec2 p1, ImVec2 c0, ImVec2 c1, GLuint tex, int tw, int th) {
    if (!dl || !tex || tw < 1 || th < 1) return;
    float aw = p1.x - p0.x;
    float ah = p1.y - p0.y;
    if (aw < 2.0f || ah < 2.0f) return;
    float aspect = (float)tw / (float)th;
    ImVec2 a = p0, b = p1;
    if (aspect > aw / ah) {
        float h = aw / aspect;
        float off = (ah - h) * 0.5f;
        a.y += off;
        b.y -= off;
    } else {
        float w = ah * aspect;
        float off = (aw - w) * 0.5f;
        a.x += off;
        b.x -= off;
    }
    dl->PushClipRect(c0, c1, true);
    dl->AddImage((ImTextureID)(intptr_t)tex, a, b);
    dl->PopClipRect();
}

static ImU32 FxLaneColor(int kind) {
    switch (kind) {
    case 0: return IM_COL32(176, 122, 48, 235);
    case 1: return IM_COL32(70, 110, 180, 235);
    case 2: return IM_COL32(110, 70, 160, 235);
    case 3:
    case 4: return IM_COL32(46, 130, 96, 235);
    case 5:
    case 6:
    case 7: return IM_COL32(70, 90, 120, 235);
    case 8: return IM_COL32(140, 70, 110, 235);
    case 9: return IM_COL32(180, 60, 150, 235);
    case 10: return IM_COL32(40, 140, 160, 235);
    case 11: return IM_COL32(70, 100, 150, 235);
    case 12: return IM_COL32(90, 90, 96, 235);
    case 13: return IM_COL32(150, 110, 60, 235);
    case 14: return IM_COL32(50, 40, 70, 235);
    case 15: return IM_COL32(40, 130, 120, 235);
    case 16: return IM_COL32(110, 110, 110, 235);
    case 17: return IM_COL32(60, 150, 90, 235);
    case 18: return IM_COL32(190, 100, 40, 235);
    case 19: return IM_COL32(150, 150, 150, 235);
    case 20: return IM_COL32(140, 90, 50, 235);
    case 21: return IM_COL32(36, 36, 42, 235);
    case 22: return IM_COL32(170, 160, 140, 235);
    case 23: return IM_COL32(176, 110, 70, 235);
    case 24: return IM_COL32(150, 110, 60, 235);
    case 25: return IM_COL32(40, 32, 28, 235);
    case 26: return IM_COL32(64, 112, 168, 235);
    case 27: return IM_COL32(72, 146, 126, 235);
    case 28: return IM_COL32(214, 220, 232, 235);
    case 29: return IM_COL32(98, 132, 186, 235);
    default: return IM_COL32(140, 70, 110, 235);
    }
}

static void DrawFxIcon(ImDrawList* dl, ImVec2 a, ImVec2 b, int kind) {
    dl->AddRectFilled(a, b, IM_COL32(16, 16, 20, 255), 4.0f);
    dl->AddRect(a, b, IM_COL32(70, 70, 80, 255), 4.0f);
    float t = (float)ImGui::GetTime();
    ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    float w = (b.x - a.x) * 0.62f;
    float h = (b.y - a.y) * 0.56f;
    auto quad = [&](ImVec2 c0, float rw, float rh, float rot, ImU32 col) {
        float hw = rw * 0.5f, hh = rh * 0.5f;
        float cs = std::cos(rot), sn = std::sin(rot);
        ImVec2 q[4];
        float xs[4] = {-hw, hw, hw, -hw};
        float ys[4] = {-hh, -hh, hh, hh};
        for (int i = 0; i < 4; i++) {
            q[i].x = c0.x + xs[i] * cs - ys[i] * sn;
            q[i].y = c0.y + xs[i] * sn + ys[i] * cs;
        }
        dl->AddQuadFilled(q[0], q[1], q[2], q[3], col);
        dl->AddQuad(q[0], q[1], q[2], q[3], IM_COL32(235, 235, 235, 200), 1.4f);
    };
    if (kind == 0) {
        float bucket = std::floor(t * 8.0f);
        float jx = (std::sin(bucket * 1.7f) * 0.5f) * (b.x - a.x) * 0.12f;
        float jy = (std::cos(bucket * 2.1f) * 0.5f) * (b.y - a.y) * 0.10f;
        quad(ImVec2(c.x + jx, c.y + jy), w, h, std::sin(bucket) * 0.08f, IM_COL32(196, 146, 64, 255));
    } else if (kind == 1) {
        quad(c, w * 0.72f, h * 0.72f, t * 1.3f, IM_COL32(86, 132, 210, 255));
    } else if (kind == 2) {
        float cw = w / 3.0f, ch = h / 3.0f;
        ImVec2 o(c.x - w * 0.5f, c.y - h * 0.5f);
        for (int y = 0; y < 3; y++) for (int x = 0; x < 3; x++) {
            ImVec2 p(o.x + x * cw + 1.5f, o.y + y * ch + 1.5f);
            dl->AddRectFilled(p, ImVec2(p.x + cw - 3.0f, p.y + ch - 3.0f), IM_COL32(120, 86, 176, 255), 1.0f);
        }
    } else if (kind == 3 || kind == 4) {
        float k = 0.5f + 0.5f * std::sin(t * 2.0f);
        float z = kind == 3 ? (0.42f + 0.58f * k) : (1.0f - 0.55f * k);
        quad(c, w * z, h * z, 0, IM_COL32(64, 156, 114, 255));
    } else if (kind >= 5 && kind <= 7) {
        float k = 0.5f + 0.5f * std::sin(t * 1.6f);
        float blur = kind == 6 ? k : (kind == 7 ? 1.0f - k : 0.75f);
        for (int i = 4; i >= 0; i--) {
            float grow = i * 3.2f * blur;
            int alpha = 28 + i * 10;
            dl->AddRectFilled(ImVec2(c.x - w * 0.42f - grow, c.y - h * 0.42f - grow),
                              ImVec2(c.x + w * 0.42f + grow, c.y + h * 0.42f + grow),
                              IM_COL32(150, 170, 190, alpha), 3.0f);
        }
        dl->AddRectFilled(ImVec2(c.x - w * 0.36f, c.y - h * 0.36f), ImVec2(c.x + w * 0.36f, c.y + h * 0.36f), IM_COL32(96, 118, 146, 230), 2.0f);
    } else if (kind == 8) {
        ImVec2 p0(c.x - w * 0.5f, c.y - h * 0.5f);
        ImVec2 p1(c.x + w * 0.5f, c.y + h * 0.5f);
        dl->AddRectFilled(p0, p1, IM_COL32(42, 24, 48, 255), 2.0f);
        for (int i = 0; i < 7; i++) {
            float y = p0.y + (i + 0.5f) * ((p1.y - p0.y) / 7.0f);
            dl->AddLine(ImVec2(p0.x, y), ImVec2(p1.x, y), IM_COL32(255, 255, 255, 36));
        }
        float n = std::fmod(std::fabs(std::sin(std::floor(t * 6.0f) * 12.9f)) * 17.0f, 1.0f);
        dl->AddCircleFilled(ImVec2(p0.x + 6.0f + n * (w - 12.0f), c.y - h * 0.12f), 2.2f, IM_COL32(245, 245, 240, 230));
        float bar = p0.y + std::fmod(t * 0.35f, 1.0f) * (p1.y - p0.y);
        dl->AddRectFilled(ImVec2(p0.x, bar), ImVec2(p1.x, bar + 2.0f), IM_COL32(255, 230, 210, 120));
    } else if (kind == 9) {
        ImVec2 p0(c.x - w * 0.5f, c.y - h * 0.5f);
        for (int i = 0; i < 5; i++) {
            float y = p0.y + i * (h / 5.0f);
            float shift = std::sin(std::floor(t * 8.0f) + i * 1.7f) * w * 0.12f;
            dl->AddRectFilled(ImVec2(p0.x + shift, y + 1), ImVec2(p0.x + w + shift, y + h / 5.0f - 1), IM_COL32(200, 70, 160, 230));
        }
    } else if (kind == 10) {
        ImVec2 o(c.x - w * 0.5f, c.y - h * 0.5f);
        int n = 5;
        float cw = w / n, ch = h / n;
        for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
            int v = 70 + ((x * 3 + y * 5) % 4) * 40;
            dl->AddRectFilled(ImVec2(o.x + x * cw, o.y + y * ch), ImVec2(o.x + (x + 1) * cw - 1.5f, o.y + (y + 1) * ch - 1.5f), IM_COL32(v, v + 20, v + 30, 255));
        }
    } else if (kind == 11) {
        dl->AddRectFilled(ImVec2(c.x - w * 0.5f, c.y - h * 0.45f), ImVec2(c.x, c.y + h * 0.45f), IM_COL32(90, 130, 190, 255));
        dl->AddRectFilled(ImVec2(c.x, c.y - h * 0.45f), ImVec2(c.x + w * 0.5f, c.y + h * 0.45f), IM_COL32(70, 100, 160, 255));
        dl->AddLine(ImVec2(c.x, c.y - h * 0.45f), ImVec2(c.x, c.y + h * 0.45f), IM_COL32(255, 255, 255, 180), 1.5f);
    } else if (kind == 12) {
        dl->AddRectFilled(ImVec2(c.x - w * 0.5f, c.y - h * 0.45f), ImVec2(c.x, c.y + h * 0.45f), IM_COL32(230, 230, 230, 255));
        dl->AddRectFilled(ImVec2(c.x, c.y - h * 0.45f), ImVec2(c.x + w * 0.5f, c.y + h * 0.45f), IM_COL32(24, 24, 28, 255));
    } else if (kind == 13) {
        dl->AddRectFilled(ImVec2(c.x - w * 0.5f, c.y - h * 0.45f), ImVec2(c.x + w * 0.5f, c.y + h * 0.45f), IM_COL32(168, 122, 64, 255), 2.0f);
    } else if (kind == 14) {
        dl->AddRectFilled(ImVec2(c.x - w * 0.5f, c.y - h * 0.45f), ImVec2(c.x + w * 0.5f, c.y + h * 0.45f), IM_COL32(180, 180, 190, 255), 2.0f);
        dl->AddRectFilled(ImVec2(c.x - w * 0.5f, c.y - h * 0.45f), ImVec2(c.x - w * 0.18f, c.y + h * 0.45f), IM_COL32(10, 8, 16, 180));
        dl->AddRectFilled(ImVec2(c.x + w * 0.18f, c.y - h * 0.45f), ImVec2(c.x + w * 0.5f, c.y + h * 0.45f), IM_COL32(10, 8, 16, 180));
    } else if (kind == 15) {
        ImVec2 prev(c.x - w * 0.5f, c.y);
        for (int i = 1; i <= 16; i++) {
            float u = i / 16.0f;
            ImVec2 p(c.x - w * 0.5f + u * w, c.y + std::sin(u * 8.0f + t * 3.0f) * h * 0.28f);
            dl->AddLine(prev, p, IM_COL32(80, 200, 180, 255), 2.0f);
            prev = p;
        }
    } else if (kind == 16) {
        dl->AddRectFilled(ImVec2(c.x - w * 0.5f, c.y - h * 0.45f), ImVec2(c.x + w * 0.5f, c.y + h * 0.45f), IM_COL32(150, 150, 150, 255), 2.0f);
        dl->AddCircleFilled(ImVec2(c.x - w * 0.12f, c.y), h * 0.16f, IM_COL32(40, 40, 40, 255));
    } else if (kind == 17) {
        dl->AddCircleFilled(c, h * 0.42f, IM_COL32(70, 170, 110, 255), 24);
        dl->AddCircle(c, h * 0.28f, IM_COL32(230, 255, 230, 180), 16, 1.5f);
    } else if (kind == 18) {
        dl->AddRectFilled(ImVec2(c.x - w * 0.5f, c.y - h * 0.45f), ImVec2(c.x + w * 0.5f, c.y + h * 0.45f), IM_COL32(40, 24, 18, 255), 2.0f);
        float u = std::fmod(t * 0.25f, 1.0f);
        dl->AddCircleFilled(ImVec2(c.x - w * 0.4f + u * w * 0.8f, c.y), h * 0.28f, IM_COL32(255, 140, 50, 180), 16);
    } else if (kind == 19) {
        dl->AddRectFilled(ImVec2(c.x - w * 0.5f, c.y - h * 0.45f), ImVec2(c.x + w * 0.5f, c.y + h * 0.45f), IM_COL32(28, 28, 32, 255), 2.0f);
        for (int i = 0; i < 8; i++) {
            float u = std::fmod(t * 0.15f + i * 0.17f, 1.0f);
            float v = std::fmod(i * 0.37f + t * 0.05f, 1.0f);
            dl->AddCircleFilled(ImVec2(c.x - w * 0.45f + u * w * 0.9f, c.y - h * 0.4f + v * h * 0.8f), 1.4f + (i % 3), IM_COL32(230, 226, 210, 200));
        }
    } else if (kind == 20) {
        ImVec2 p0(c.x - w * 0.5f, c.y - h * 0.28f);
        ImVec2 p1(c.x + w * 0.5f, c.y + h * 0.28f);
        dl->AddRectFilled(p0, p1, IM_COL32(92, 58, 32, 255), 3.0f);
        dl->AddCircleFilled(ImVec2(c.x - w * 0.24f, c.y), h * 0.22f, IM_COL32(210, 170, 90, 255), 16);
        dl->AddCircleFilled(ImVec2(c.x + w * 0.24f, c.y), h * 0.22f, IM_COL32(210, 170, 90, 255), 16);
        dl->AddCircleFilled(ImVec2(c.x - w * 0.24f, c.y), h * 0.07f, IM_COL32(40, 28, 18, 255), 10);
        dl->AddCircleFilled(ImVec2(c.x + w * 0.24f, c.y), h * 0.07f, IM_COL32(40, 28, 18, 255), 10);
    } else if (kind == 21) {
        ImVec2 p0(c.x - w * 0.5f, c.y - h * 0.45f);
        ImVec2 p1(c.x + w * 0.5f, c.y + h * 0.45f);
        dl->AddRectFilled(p0, p1, IM_COL32(18, 18, 20, 255), 2.0f);
        dl->AddRectFilled(ImVec2(p0.x + w * 0.16f, p0.y + 3), ImVec2(p1.x - w * 0.16f, p1.y - 3), IM_COL32(70, 78, 90, 255), 1.0f);
        for (int i = 0; i < 4; i++) {
            float y = p0.y + 4.0f + i * ((p1.y - p0.y - 8.0f) / 4.0f);
            dl->AddRectFilled(ImVec2(p0.x + 3, y), ImVec2(p0.x + w * 0.10f, y + 4.0f), IM_COL32(210, 206, 190, 230));
            dl->AddRectFilled(ImVec2(p1.x - w * 0.10f, y), ImVec2(p1.x - 3, y + 4.0f), IM_COL32(210, 206, 190, 230));
        }
    } else if (kind == 22 || kind == 23 || kind == 24) {
        ImU32 base = kind == 23 ? IM_COL32(150, 90, 55, 255) : (kind == 24 ? IM_COL32(130, 96, 52, 255) : IM_COL32(50, 48, 46, 255));
        dl->AddRectFilled(ImVec2(c.x - w * 0.5f, c.y - h * 0.45f), ImVec2(c.x + w * 0.5f, c.y + h * 0.45f), base, 2.0f);
        float s = std::fmod(t * 0.4f, 1.0f);
        dl->AddLine(ImVec2(c.x - w * 0.35f + s * w * 0.15f, c.y - h * 0.45f), ImVec2(c.x - w * 0.32f + s * w * 0.15f, c.y + h * 0.45f), IM_COL32(240, 236, 220, 180), 1.2f);
        for (int i = 0; i < 6; i++) {
            float u = std::fmod(i * 0.19f + t * 0.08f, 1.0f);
            float v = std::fmod(i * 0.41f, 1.0f);
            dl->AddCircleFilled(ImVec2(c.x - w * 0.42f + u * w * 0.84f, c.y - h * 0.38f + v * h * 0.76f), 1.3f, IM_COL32(245, 240, 230, 210));
        }
    } else if (kind == 25) {
        dl->AddCircleFilled(c, h * 0.42f, IM_COL32(28, 22, 18, 255), 24);
        dl->AddCircle(c, h * 0.30f, IM_COL32(180, 140, 70, 200), 20, 1.2f);
        dl->AddCircle(c, h * 0.18f, IM_COL32(180, 140, 70, 160), 16, 1.0f);
        dl->AddCircleFilled(c, h * 0.07f, IM_COL32(210, 180, 110, 255), 12);
    } else if (kind == 26) {
        ImVec2 p0(c.x - w * 0.46f, c.y);
        ImVec2 p1(c.x + w * 0.46f, c.y);
        for (int i = -2; i <= 2; i++) {
            int a = 40 + (2 - std::abs(i)) * 50;
            dl->AddLine(ImVec2(p0.x, p0.y + i * 3.2f), ImVec2(p1.x, p1.y + i * 3.2f), IM_COL32(170, 200, 230, a), 2.0f);
        }
    } else if (kind == 27) {
        ImVec2 p0(c.x - w * 0.46f, c.y - h * 0.42f);
        ImVec2 p1(c.x + w * 0.46f, c.y + h * 0.42f);
        for (int i = 0; i < 6; i++) {
            float u = (float)i / 5.0f;
            int a = 40 + (int)(u * 200.0f);
            float x0 = p0.x + u * (p1.x - p0.x);
            float x1 = x0 + (p1.x - p0.x) / 6.0f - 1.0f;
            dl->AddRectFilled(ImVec2(x0, p0.y), ImVec2(x1, p1.y), IM_COL32(90, 170, 150, a));
        }
    } else if (kind == 28) {
        dl->AddRectFilled(ImVec2(c.x - w * 0.46f, c.y - h * 0.40f), ImVec2(c.x + w * 0.46f, c.y + h * 0.40f), IM_COL32(36, 40, 48, 255), 2.0f);
        dl->AddLine(ImVec2(c.x - w * 0.34f, c.y), ImVec2(c.x + w * 0.34f, c.y), IM_COL32(236, 240, 246, 255), 1.6f);
        dl->AddLine(ImVec2(c.x, c.y - h * 0.30f), ImVec2(c.x, c.y + h * 0.30f), IM_COL32(236, 240, 246, 255), 1.6f);
        dl->AddCircle(c, h * 0.16f, IM_COL32(236, 240, 246, 255), 16, 1.4f);
    } else if (kind == 29) {
        float k = std::sin(t * 2.6f);
        if (k < 0) k = 0;
        for (int i = 4; i >= 0; i--) {
            float grow = i * 4.2f * k;
            int a = 22 + (int)((4 - i) * 16 * (0.3f + k));
            dl->AddCircleFilled(c, h * 0.18f + grow, IM_COL32(150, 180, 214, a), 24);
        }
        dl->AddCircleFilled(c, h * 0.14f, IM_COL32(88, 118, 158, 235), 20);
    } else {
        quad(c, w * 0.7f, h * 0.7f, 0, IM_COL32(120, 120, 120, 255));
    }
}

static void EnsureFxPlate() {
#ifdef _WIN32
    static int done = 0;
    if (done) return;
    done = 1;
    int nbytes = 0;
    const unsigned char* bytes = FxPlatePng(&nbytes);
    if (!bytes || nbytes < 32) return;
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ownCo = (co == S_OK);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)nbytes);
    if (!mem) {
        if (ownCo) CoUninitialize();
        return;
    }
    void* locked = GlobalLock(mem);
    if (locked) memcpy(locked, bytes, (size_t)nbytes);
    GlobalUnlock(mem);
    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(mem, TRUE, &stream) != S_OK) {
        GlobalFree(mem);
        if (ownCo) CoUninitialize();
        return;
    }
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr)) hr = factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder);
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = factory->CreateFormatConverter(&conv);
    if (SUCCEEDED(hr)) {
        bool bgra = false;
        hr = conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
        if (FAILED(hr)) {
            bgra = true;
            hr = conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
        }
        UINT pw = 0, ph = 0;
        if (SUCCEEDED(hr)) hr = conv->GetSize(&pw, &ph);
        if (SUCCEEDED(hr) && pw >= 2 && ph >= 2 && pw <= 4096 && ph <= 4096) {
            std::vector<unsigned char> px((size_t)pw * ph * 4);
            hr = conv->CopyPixels(nullptr, pw * 4, (UINT)px.size(), px.data());
            if (SUCCEEDED(hr)) {
                if (bgra) {
                    for (size_t i = 0; i + 3 < px.size(); i += 4) {
                        unsigned char tmp = px[i];
                        px[i] = px[i + 2];
                        px[i + 2] = tmp;
                    }
                }
                OverlaySetPreviewPlate(px.data(), (int)pw, (int)ph);
            }
        }
    }
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (factory) factory->Release();
    stream->Release();
    if (ownCo) CoUninitialize();
#else
    (void)0;
#endif
}

static void RenderFloatingOnTop() {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    ImDrawData* src = ImGui::GetDrawData();
    if (!ctx || !src) return;
    ImDrawData data;
    data.Valid = true;
    data.DisplayPos = src->DisplayPos;
    data.DisplaySize = src->DisplaySize;
    data.FramebufferScale = src->FramebufferScale;
    data.OwnerViewport = src->OwnerViewport;
    for (int i = 0; i < ctx->Windows.Size; i++) {
        ImGuiWindow* w = ctx->Windows[i];
        if (!w || !w->Active || w->Hidden || w->DrawList->VtxBuffer.Size <= 0) continue;
        if (w->Flags & ImGuiWindowFlags_ChildWindow) continue;
        if (strcmp(w->Name, "Editor") == 0) continue;
        if (strcmp(w->Name, "##previewdim") == 0 || strcmp(w->Name, "##previewstage") == 0) continue;
        data.CmdLists.push_back(w->DrawList);
        data.TotalVtxCount += w->DrawList->VtxBuffer.Size;
        data.TotalIdxCount += w->DrawList->IdxBuffer.Size;
    }
    data.CmdListsCount = data.CmdLists.Size;
    if (data.CmdListsCount > 0) ImGui_ImplOpenGL3_RenderDrawData(&data);
}

static void RenderWindowOnTop(const char* name) {
    ImGuiContext* ctx = ImGui::GetCurrentContext();
    ImDrawData* src = ImGui::GetDrawData();
    if (!ctx || !src || !name) return;
    ImDrawData data;
    data.Valid = true;
    data.DisplayPos = src->DisplayPos;
    data.DisplaySize = src->DisplaySize;
    data.FramebufferScale = src->FramebufferScale;
    data.OwnerViewport = src->OwnerViewport;
    for (int i = 0; i < ctx->Windows.Size; i++) {
        ImGuiWindow* w = ctx->Windows[i];
        if (!w || !w->Active || w->Hidden || strcmp(w->Name, name) != 0) continue;
        if (w->DrawList->VtxBuffer.Size <= 0) continue;
        data.CmdLists.push_back(w->DrawList);
        data.TotalVtxCount += w->DrawList->VtxBuffer.Size;
        data.TotalIdxCount += w->DrawList->IdxBuffer.Size;
        break;
    }
    data.CmdListsCount = data.CmdLists.Size;
    if (data.CmdListsCount > 0) ImGui_ImplOpenGL3_RenderDrawData(&data);
}

static float GlyphWidth(ImFont* font, float size, unsigned cp) {
    const ImFontGlyph* g = font->FindGlyph((ImWchar)cp);
    if (!g) return size * 0.5f;
    return g->AdvanceX * (size / font->FontSize);
}

static float TextWidth(ImFont* font, float size, const std::string& s) {
    const char* p = s.c_str();
    float w = 0;
    while (*p) w += GlyphWidth(font, size, DecodeUtf8(p));
    return w;
}

static void WrapBalanced(ImFont* font, float size, const std::string& text, float maxW, std::vector<std::string>& lines) {
    lines.clear();
    std::string src = text;
    for (char& ch : src) if (ch == '\n' || ch == '\r') ch = ' ';
    if (src.empty() || !font || maxW < 8.0f) return;
    if (TextWidth(font, size, src) <= maxW) { lines.push_back(src); return; }
    std::vector<std::string> words;
    std::string word;
    for (char ch : src) {
        if (ch == ' ') {
            if (!word.empty()) { words.push_back(word); word.clear(); }
        } else word.push_back(ch);
    }
    if (!word.empty()) words.push_back(word);
    if (words.empty()) return;
    std::string line;
    for (const auto& w : words) {
        std::string trial = line.empty() ? w : line + " " + w;
        if (!line.empty() && TextWidth(font, size, trial) > maxW) {
            lines.push_back(line);
            line = w;
        } else line = trial;
    }
    if (!line.empty()) lines.push_back(line);
    if (lines.size() == 2) {
        float a = TextWidth(font, size, lines[0]);
        float b = TextWidth(font, size, lines[1]);
        if (a > b * 1.65f) {
            std::vector<std::string> again;
            std::string all = lines[0] + " " + lines[1];
            float half = TextWidth(font, size, all) * 0.5f;
            std::string left, bestL, bestR;
            float best = 1e9f;
            std::vector<std::string> ww;
            std::string wd;
            for (char ch : all) {
                if (ch == ' ') { if (!wd.empty()) { ww.push_back(wd); wd.clear(); } }
                else wd.push_back(ch);
            }
            if (!wd.empty()) ww.push_back(wd);
            for (size_t i = 0; i + 1 < ww.size(); i++) {
                if (!left.empty()) left += " ";
                left += ww[i];
                std::string right;
                for (size_t j = i + 1; j < ww.size(); j++) {
                    if (!right.empty()) right += " ";
                    right += ww[j];
                }
                float d = std::fabs(TextWidth(font, size, left) - half);
                if (d < best && TextWidth(font, size, left) <= maxW && TextWidth(font, size, right) <= maxW) {
                    best = d; bestL = left; bestR = right;
                }
            }
            if (!bestL.empty()) { lines.clear(); lines.push_back(bestL); lines.push_back(bestR); }
        }
    }
}

static float AtlasAlpha(float ax, float ay) {
    if (fontAtlas.empty() || fontAtlasW < 2 || fontAtlasH < 2) return 0.0f;
    ax -= 0.5f;
    ay -= 0.5f;
    int x0 = (int)std::floor(ax);
    int y0 = (int)std::floor(ay);
    float tx = ax - (float)x0;
    float ty = ay - (float)y0;
    auto at = [&](int x, int y) -> float {
        if (x < 0 || y < 0 || x >= fontAtlasW || y >= fontAtlasH) return 0.0f;
        return fontAtlas[(size_t)y * (size_t)fontAtlasW + (size_t)x] * (1.0f / 255.0f);
    };
    float a0 = at(x0, y0) * (1.0f - tx) + at(x0 + 1, y0) * tx;
    float a1 = at(x0, y0 + 1) * (1.0f - tx) + at(x0 + 1, y0 + 1) * tx;
    return a0 * (1.0f - ty) + a1 * ty;
}

static void BlendPixel(uint8_t* d, unsigned char cr, unsigned char cg, unsigned char cb, float a) {
    if (a < 0.004f) return;
    if (a > 1.0f) a = 1.0f;
    float inv = 1.0f - a;
    d[0] = (uint8_t)std::lround(cr * a + d[0] * inv);
    d[1] = (uint8_t)std::lround(cg * a + d[1] * inv);
    d[2] = (uint8_t)std::lround(cb * a + d[2] * inv);
    d[3] = 255;
}

static void StampGlyph(uint8_t* canvas, int cw, int ch, const ImFontGlyph* g, float x0, float y0, float x1, float y1,
                       unsigned char cr, unsigned char cg, unsigned char cb,
                       unsigned char br, unsigned char bgc, unsigned char bb, float edge, float opacity = 1.0f) {
    if (!g || fontAtlas.empty() || x1 <= x0 || y1 <= y0) return;
    float gw = x1 - x0;
    float gh = y1 - y0;
    float pad = edge > 0.2f ? edge : 0.0f;
    int ix0 = (int)std::floor(x0 - pad);
    int iy0 = (int)std::floor(y0 - pad);
    int ix1 = (int)std::ceil(x1 + pad);
    int iy1 = (int)std::ceil(y1 + pad);
    auto sampleAt = [&](float px, float py) -> float {
        float u = (px - x0) / gw;
        float v = (py - y0) / gh;
        if (u < 0.0f || v < 0.0f || u > 1.0f || v > 1.0f) return 0.0f;
        float ax = (g->U0 + u * (g->U1 - g->U0)) * (float)fontAtlasW;
        float ay = (g->V0 + v * (g->V1 - g->V0)) * (float)fontAtlasH;
        float minX = g->U0 * (float)fontAtlasW + 0.5f;
        float maxX = g->U1 * (float)fontAtlasW - 0.5f;
        float minY = g->V0 * (float)fontAtlasH + 0.5f;
        float maxY = g->V1 * (float)fontAtlasH - 0.5f;
        if (maxX < minX) { minX = maxX = (minX + maxX) * 0.5f; }
        if (maxY < minY) { minY = maxY = (minY + maxY) * 0.5f; }
        if (ax < minX) ax = minX;
        if (ax > maxX) ax = maxX;
        if (ay < minY) ay = minY;
        if (ay > maxY) ay = maxY;
        return AtlasAlpha(ax, ay);
    };
    const int rings = pad > 0.2f ? 1 : 0;
    const int spokes = 16;
    for (int y = iy0; y < iy1; y++) {
        if (y < 0 || y >= ch) continue;
        for (int x = ix0; x < ix1; x++) {
            if (x < 0 || x >= cw) continue;
            float px = (float)x + 0.5f;
            float py = (float)y + 0.5f;
            float fill = sampleAt(px, py);
            float stroke = fill;
            for (int ring = 1; ring <= rings; ring++) {
                float rad = pad * ((float)ring / (float)rings);
                for (int k = 0; k < spokes; k++) {
                    float ang = (float)k * 6.2831853f / (float)spokes + (ring == 2 ? 0.26f : 0.0f);
                    stroke = std::max(stroke, sampleAt(px - std::cos(ang) * rad, py - std::sin(ang) * rad));
                }
            }
            uint8_t* d = canvas + ((size_t)y * (size_t)cw + (size_t)x) * 4;
            if (rings) BlendPixel(d, br, bgc, bb, stroke);
            BlendPixel(d, cr, cg, cb, fill * opacity);
        }
    }
}

static void DrawFontGrow(uint8_t* canvas, int cw, int ch, ImFont* font, float size, float x, float y,
                         const std::string& text, float grow,
                         unsigned char cr, unsigned char cg, unsigned char cb, float opacity) {
    if (!canvas || !font || text.empty() || opacity < 0.004f || size < 1.0f) return;
    if (font->FontSize < 1.0f) return;
    float scale = size / font->FontSize;
    const char* p = text.c_str();
    while (*p) {
        unsigned cp = DecodeUtf8(p);
        const ImFontGlyph* glyph = font->FindGlyph((ImWchar)cp);
        if (!glyph) { x += size * 0.5f; continue; }
        StampGlyph(canvas, cw, ch, glyph,
                   x + glyph->X0 * scale - grow, y + glyph->Y0 * scale - grow,
                   x + glyph->X1 * scale + grow, y + glyph->Y1 * scale + grow,
                   cr, cg, cb, 0, 0, 0, 0.0f, opacity);
        x += glyph->AdvanceX * scale;
    }
}

struct TitleShell {
    float shadeGrow = 0.0f;
    float shadeY = 0.0f;
    float shadeGrow2 = 0.0f;
    float shadeY2 = 0.0f;
    float edgeOuter = 0.0f;
    float edgeInner = 0.0f;
};

static TitleShell TitleShellOf(float size, float edgeAmt, float thick = 1.0f) {
    TitleShell s;
    if (thick < 0.0f) thick = 0.0f;
    if (thick > 4.0f) thick = 4.0f;
    s.shadeGrow = size * 0.042f * thick;
    s.shadeY = size * 0.020f * thick;
    s.shadeGrow2 = size * 0.014f * thick;
    s.shadeY2 = size * 0.008f * thick;
    if (edgeAmt > 0.001f) {
        s.edgeOuter = size * edgeAmt * 1.40f;
        s.edgeInner = size * edgeAmt * 0.62f;
    }
    return s;
}

static void DrawTextLine(uint8_t* canvas, int cw, int ch, ImFont* font, float size, float x, float y, const std::string& text,
                         unsigned char cr, unsigned char cg, unsigned char cb,
                         unsigned char br, unsigned char bgc, unsigned char bb, float edge, float opacity = 1.0f) {
    if (!font || text.empty() || opacity < 0.004f) return;
    float shade = 0.46f;
    TitleShell sh = TitleShellOf(size, 0.0f);
    if (edge > 0.2f) {
        sh.edgeOuter = edge * 1.15f;
        sh.edgeInner = edge * 0.55f;
    }
    DrawFontGrow(canvas, cw, ch, font, size, x, y + sh.shadeY, text, sh.shadeGrow, 0, 0, 0, shade * 0.22f * opacity);
    DrawFontGrow(canvas, cw, ch, font, size, x + size * 0.004f, y + sh.shadeY2, text, sh.shadeGrow2, 0, 0, 0, shade * 0.40f * opacity);
    if (sh.edgeOuter > 0.2f) {
        DrawFontGrow(canvas, cw, ch, font, size, x, y, text, sh.edgeOuter, br, bgc, bb, 0.40f * opacity);
        DrawFontGrow(canvas, cw, ch, font, size, x, y, text, sh.edgeInner, br, bgc, bb, 0.95f * opacity);
    }
    DrawFontGrow(canvas, cw, ch, font, size, x, y, text, 0.0f, cr, cg, cb, opacity);
}

static void ActiveSubs(float t, std::vector<int>& ids) {
    ids.clear();
    for (int i = 0; i < (int)subs.size(); i++) {
        if (subs[i].text.empty()) continue;
        if (t < subs[i].start || t >= subs[i].start + subs[i].duration) continue;
        ids.push_back(i);
    }
}

struct TitleRecipe {
    const char* name;
    const char* text;
    const char* sub;
    float x, y, dur;
    float sizeK, subK, track;
    int align, bar, above, face, script;
    float fr, fg, fb;
    float er, eg, eb;
    float edgeAmt, shade;
    int rule, frame, ghost;
    int motif;
    int look = 0;
};

static const TitleRecipe kTitleMore[] = {
    {"Chapter", "Chapter", "One", 0.50f, 0.42f, 4.5f, 0.058f, 0.026f, 0.16f, 0, 0, 1, 0, 0, 0.93f, 0.88f, 0.74f, 0.40f, 0.32f, 0.18f, 0.000f, 0.22f, 3, 0, 0},
    {"Epigraph", "Still", "", 0.50f, 0.62f, 5.0f, 0.040f, 0.024f, 0.02f, 0, 0, 0, 2, 0, 0.90f, 0.86f, 0.78f, 0.20f, 0.16f, 0.10f, 0.000f, 0.30f, 0, 0, 0},
    {"Novel", "Novel", "A story", 0.50f, 0.46f, 5.0f, 0.092f, 0.030f, 0.04f, 0, 0, 0, 3, 1, 0.96f, 0.91f, 0.78f, 0.30f, 0.22f, 0.12f, 0.008f, 0.28f, 1, 0, 0},
    {"Folio", "iv", "", 0.14f, 0.12f, 3.5f, 0.028f, 0.020f, 0.20f, 1, 0, 0, 0, 0, 0.82f, 0.78f, 0.68f, 0.10f, 0.08f, 0.05f, 0.000f, 0.15f, 0, 0, 0},
    {"Verse", "Line", "and line", 0.20f, 0.55f, 5.0f, 0.046f, 0.030f, 0.00f, 1, 0, 0, 2, 0, 0.95f, 0.90f, 0.80f, 0.25f, 0.18f, 0.10f, 0.000f, 0.32f, 0, 0, 0},
    {"Colophon", "Colophon", "of the book", 0.50f, 0.78f, 5.0f, 0.044f, 0.024f, 0.08f, 0, 0, 0, 0, 1, 0.93f, 0.88f, 0.74f, 0.35f, 0.28f, 0.16f, 0.000f, 0.24f, 3, 0, 0},
    {"Toon", "BOOM", "", 0.50f, 0.46f, 2.5f, 0.120f, 0.030f, 0.00f, 0, 0, 0, 3, 0, 1.00f, 0.86f, 0.15f, 0.12f, 0.05f, 0.02f, 0.040f, 0.35f, 0, 0, 0},
    {"Sticker", "WOW", "hey", 0.50f, 0.70f, 3.0f, 0.070f, 0.032f, 0.00f, 0, 1, 0, 3, 0, 1.00f, 1.00f, 1.00f, 0.95f, 0.25f, 0.55f, 0.030f, 0.20f, 0, 0, 0},
    {"Bubble", "Pop", "", 0.50f, 0.48f, 2.8f, 0.100f, 0.030f, 0.00f, 0, 0, 0, 3, 0, 0.35f, 0.88f, 1.00f, 1.00f, 1.00f, 1.00f, 0.028f, 0.30f, 0, 0, 0},
    {"Fable", "a tale", "once", 0.50f, 0.50f, 5.0f, 0.064f, 0.032f, 0.00f, 0, 0, 1, 2, 0, 0.98f, 0.86f, 0.42f, 0.40f, 0.22f, 0.08f, 0.000f, 0.34f, 0, 0, 0},
    {"Comic", "POW", "", 0.50f, 0.46f, 2.2f, 0.110f, 0.030f, 0.00f, 0, 0, 0, 3, 0, 1.00f, 1.00f, 1.00f, 0.02f, 0.02f, 0.02f, 0.046f, 0.15f, 0, 0, 1},
    {"Candy", "Sweet", "", 0.50f, 0.48f, 3.5f, 0.080f, 0.030f, 0.00f, 0, 0, 0, 2, 0, 1.00f, 0.55f, 0.78f, 1.00f, 0.80f, 0.90f, 0.000f, 0.42f, 0, 0, 0},
    {"Hud", "TARGET", "04", 0.50f, 0.50f, 3.5f, 0.050f, 0.024f, 0.18f, 0, 0, 0, 1, 0, 0.45f, 0.95f, 1.00f, 0.20f, 0.55f, 0.70f, 0.000f, 0.45f, 0, 1, 0},
    {"Terminal", "ONLINE", "SYS", 0.50f, 0.80f, 4.0f, 0.046f, 0.022f, 0.10f, 0, 1, 0, 1, 0, 0.40f, 1.00f, 0.55f, 0.05f, 0.20f, 0.08f, 0.000f, 0.10f, 0, 0, 0},
    {"Holo", "HOLO", "", 0.50f, 0.46f, 4.0f, 0.072f, 0.026f, 0.12f, 0, 0, 0, 1, 0, 0.55f, 0.95f, 1.00f, 0.25f, 0.55f, 1.00f, 0.000f, 0.70f, 0, 0, 1},
    {"Alert", "WARNING", "", 0.50f, 0.50f, 3.0f, 0.060f, 0.024f, 0.10f, 0, 1, 0, 3, 0, 1.00f, 0.82f, 0.15f, 0.20f, 0.10f, 0.00f, 0.000f, 0.20f, 0, 2, 0},
    {"Vector", "NODE", "17", 0.50f, 0.46f, 3.5f, 0.048f, 0.022f, 0.14f, 0, 0, 0, 1, 0, 0.65f, 0.78f, 1.00f, 0.30f, 0.40f, 0.70f, 0.000f, 0.35f, 0, 1, 0},
    {"Orbit", "SECTOR", "9", 0.50f, 0.46f, 4.0f, 0.046f, 0.022f, 0.22f, 0, 0, 0, 1, 0, 0.90f, 0.95f, 1.00f, 0.55f, 0.75f, 0.90f, 0.000f, 0.30f, 0, 3, 0},
    {"News", "Name", "Live", 0.50f, 0.84f, 4.0f, 0.042f, 0.024f, 0.02f, 0, 1, 0, 1, 0, 1.00f, 1.00f, 1.00f, 0.05f, 0.05f, 0.05f, 0.000f, 0.12f, 0, 0, 0},
    {"Doc", "Subject", "City", 0.16f, 0.78f, 5.0f, 0.040f, 0.024f, 0.04f, 1, 0, 0, 1, 0, 0.96f, 0.96f, 0.96f, 0.80f, 0.80f, 0.80f, 0.000f, 0.28f, 1, 0, 0},
    {"Impact", "NOW", "", 0.50f, 0.46f, 2.4f, 0.120f, 0.030f, 0.00f, 0, 0, 0, 3, 0, 1.00f, 1.00f, 1.00f, 0.00f, 0.00f, 0.00f, 0.020f, 0.65f, 0, 0, 0},
    {"Siren", "BREAKING", "", 0.50f, 0.18f, 3.0f, 0.055f, 0.024f, 0.08f, 0, 1, 0, 3, 0, 1.00f, 0.28f, 0.22f, 0.20f, 0.02f, 0.02f, 0.000f, 0.18f, 0, 0, 0},
    {"Field", "Unit", "04", 0.16f, 0.72f, 4.0f, 0.040f, 0.022f, 0.06f, 1, 0, 0, 1, 0, 0.86f, 0.82f, 0.62f, 0.30f, 0.28f, 0.16f, 0.000f, 0.30f, 0, 3, 0},
    {"Reel", "Scene", "01", 0.50f, 0.50f, 4.0f, 0.070f, 0.026f, 0.06f, 0, 0, 0, 3, 0, 0.93f, 0.86f, 0.70f, 0.40f, 0.32f, 0.18f, 0.000f, 0.30f, 1, 0, 0},
    {"Neon", "NEON", "", 0.50f, 0.46f, 3.5f, 0.090f, 0.028f, 0.06f, 0, 0, 0, 3, 0, 1.00f, 0.15f, 0.75f, 0.20f, 0.90f, 1.00f, 0.000f, 0.75f, 0, 0, 1},
    {"Chrome", "STEEL", "", 0.50f, 0.46f, 3.5f, 0.090f, 0.028f, 0.08f, 0, 0, 0, 3, 0, 0.92f, 0.90f, 0.84f, 0.35f, 0.30f, 0.22f, 0.020f, 0.50f, 0, 0, 0},
    {"Grid", "A-17", "GRID", 0.50f, 0.46f, 3.5f, 0.052f, 0.022f, 0.16f, 0, 0, 0, 1, 0, 0.50f, 1.00f, 0.85f, 0.15f, 0.45f, 0.40f, 0.000f, 0.35f, 0, 2, 0},
    {"Glitch", "ERROR", "", 0.50f, 0.46f, 2.6f, 0.084f, 0.026f, 0.04f, 0, 0, 0, 3, 0, 1.00f, 1.00f, 1.00f, 1.00f, 0.20f, 0.85f, 0.000f, 0.20f, 0, 0, 1},
    {"Future", "2084", "", 0.50f, 0.46f, 4.0f, 0.062f, 0.024f, 0.28f, 0, 0, 0, 1, 0, 0.90f, 0.95f, 1.00f, 0.40f, 0.70f, 1.00f, 0.000f, 0.22f, 0, 0, 0},
    {"Eclipse", "VOID", "", 0.50f, 0.46f, 4.0f, 0.100f, 0.028f, 0.10f, 0, 0, 0, 3, 0, 0.96f, 0.96f, 0.98f, 0.05f, 0.05f, 0.08f, 0.018f, 0.55f, 0, 0, 0},
    {"Sonnet", "Sonnet", "xiv", 0.50f, 0.40f, 5.0f, 0.050f, 0.026f, 0.06f, 0, 0, 0, 0, 1, 0.94f, 0.88f, 0.74f, 0.45f, 0.32f, 0.16f, 0.000f, 0.34f, 0, 0, 0, 2},
    {"Margin", "Margin", "", 0.18f, 0.38f, 4.5f, 0.042f, 0.022f, 0.10f, 1, 0, 0, 0, 0, 0.90f, 0.86f, 0.76f, 0.35f, 0.28f, 0.16f, 0.000f, 0.22f, 0, 0, 0, 12},
    {"Quarto", "QUARTO", "1611", 0.50f, 0.46f, 4.5f, 0.046f, 0.022f, 0.24f, 0, 0, 0, 3, 0, 0.93f, 0.76f, 0.38f, 0.40f, 0.26f, 0.10f, 0.000f, 0.26f, 0, 0, 0, 3},
    {"Preface", "Preface", "to the reader", 0.50f, 0.48f, 5.5f, 0.056f, 0.028f, 0.02f, 0, 0, 1, 2, 1, 0.96f, 0.90f, 0.78f, 0.30f, 0.22f, 0.12f, 0.000f, 0.40f, 0, 0, 0, 2},
    {"Ode", "Ode", "", 0.50f, 0.44f, 5.0f, 0.086f, 0.028f, 0.00f, 0, 0, 0, 2, 0, 0.98f, 0.84f, 0.46f, 0.45f, 0.28f, 0.10f, 0.000f, 0.46f, 0, 0, 0, 2},
    {"Index", "Index", "A to Z", 0.16f, 0.82f, 4.0f, 0.036f, 0.020f, 0.12f, 1, 0, 0, 0, 0, 0.86f, 0.82f, 0.72f, 0.28f, 0.22f, 0.12f, 0.000f, 0.18f, 0, 0, 0, 12},
    {"Zap", "ZAP", "", 0.50f, 0.46f, 2.2f, 0.130f, 0.028f, 0.00f, 0, 0, 0, 3, 0, 1.00f, 0.90f, 0.10f, 0.08f, 0.04f, 0.00f, 0.048f, 0.22f, 0, 0, 0, 15},
    {"Bounce", "HEY", "", 0.50f, 0.52f, 2.6f, 0.090f, 0.028f, 0.00f, 0, 0, 0, 3, 0, 1.00f, 1.00f, 1.00f, 1.00f, 0.35f, 0.62f, 0.000f, 0.15f, 0, 0, 0, 5},
    {"Doodle", "yay", "", 0.50f, 0.48f, 3.0f, 0.078f, 0.028f, 0.00f, 0, 0, 0, 2, 0, 1.00f, 0.45f, 0.38f, 1.00f, 0.75f, 0.40f, 0.000f, 0.30f, 0, 0, 0, 4},
    {"Splash", "SPLASH", "", 0.50f, 0.46f, 2.4f, 0.100f, 0.028f, 0.02f, 0, 0, 0, 3, 0, 0.25f, 0.85f, 1.00f, 1.00f, 0.45f, 0.10f, 0.036f, 0.20f, 0, 0, 1, 4},
    {"Popart", "POP", "", 0.50f, 0.46f, 2.3f, 0.120f, 0.028f, 0.00f, 0, 0, 0, 3, 0, 1.00f, 0.15f, 0.55f, 0.15f, 0.90f, 1.00f, 0.000f, 0.18f, 0, 0, 1, 15},
    {"Fairy", "Once", "upon", 0.50f, 0.46f, 4.0f, 0.064f, 0.032f, 0.00f, 0, 0, 1, 2, 1, 1.00f, 0.82f, 0.45f, 0.55f, 0.30f, 0.10f, 0.000f, 0.42f, 0, 0, 0, 2},
    {"Warp", "WARP", "", 0.50f, 0.44f, 3.2f, 0.072f, 0.024f, 0.26f, 0, 0, 0, 1, 0, 0.45f, 0.95f, 1.00f, 0.15f, 0.45f, 0.80f, 0.000f, 0.35f, 0, 0, 0, 11},
    {"Cipher", "CIPHER", "09", 0.50f, 0.50f, 3.6f, 0.046f, 0.022f, 0.14f, 0, 0, 0, 1, 0, 0.35f, 1.00f, 0.62f, 0.08f, 0.35f, 0.18f, 0.000f, 0.20f, 0, 0, 0, 1},
    {"Laser", "LOCK", "", 0.50f, 0.46f, 2.6f, 0.080f, 0.024f, 0.08f, 0, 0, 0, 3, 0, 1.00f, 0.22f, 0.18f, 0.25f, 0.02f, 0.02f, 0.012f, 0.30f, 0, 0, 0, 6},
    {"Probe", "PROBE", "7", 0.50f, 0.46f, 3.5f, 0.048f, 0.022f, 0.18f, 0, 0, 0, 1, 0, 0.78f, 0.90f, 1.00f, 0.35f, 0.55f, 0.85f, 0.000f, 0.28f, 0, 0, 0, 14},
    {"Nexus", "NEXUS", "", 0.50f, 0.48f, 3.5f, 0.058f, 0.022f, 0.12f, 0, 0, 0, 1, 0, 0.88f, 0.94f, 1.00f, 0.20f, 0.35f, 0.70f, 0.000f, 0.18f, 0, 0, 0, 10},
    {"Pulse", "PULSE", "", 0.50f, 0.46f, 3.0f, 0.062f, 0.022f, 0.20f, 0, 0, 0, 1, 0, 0.55f, 1.00f, 0.90f, 0.10f, 0.55f, 0.50f, 0.000f, 0.25f, 0, 0, 1, 9},
    {"Dispatch", "UNIT", "12", 0.50f, 0.82f, 4.0f, 0.044f, 0.022f, 0.08f, 0, 0, 0, 1, 0, 1.00f, 1.00f, 1.00f, 0.90f, 0.25f, 0.15f, 0.000f, 0.16f, 0, 0, 0, 7},
    {"Raid", "RAID", "", 0.50f, 0.46f, 2.2f, 0.120f, 0.026f, 0.02f, 0, 0, 0, 3, 0, 1.00f, 1.00f, 1.00f, 0.00f, 0.00f, 0.00f, 0.028f, 0.70f, 0, 0, 0, 8},
    {"Dossier", "FILE", "04", 0.18f, 0.78f, 4.5f, 0.040f, 0.022f, 0.06f, 1, 0, 0, 1, 0, 0.90f, 0.88f, 0.78f, 0.55f, 0.42f, 0.18f, 0.000f, 0.24f, 1, 0, 0, 7},
    {"Bulletin", "LIVE", "Desk", 0.50f, 0.84f, 3.5f, 0.042f, 0.022f, 0.04f, 0, 1, 0, 1, 0, 1.00f, 1.00f, 1.00f, 0.85f, 0.12f, 0.10f, 0.000f, 0.10f, 0, 0, 0, 13},
    {"Combat", "GO", "", 0.50f, 0.46f, 2.0f, 0.115f, 0.026f, 0.00f, 0, 0, 0, 3, 0, 1.00f, 0.28f, 0.16f, 0.15f, 0.02f, 0.02f, 0.020f, 0.45f, 0, 0, 0, 6},
    {"Archive", "ARCHIVE", "1962", 0.50f, 0.72f, 4.5f, 0.044f, 0.022f, 0.12f, 0, 0, 0, 0, 0, 0.86f, 0.74f, 0.52f, 0.35f, 0.24f, 0.12f, 0.000f, 0.32f, 0, 0, 0, 12},
    {"Prism", "PRISM", "", 0.50f, 0.44f, 3.4f, 0.088f, 0.024f, 0.10f, 0, 0, 0, 3, 0, 1.00f, 1.00f, 1.00f, 1.00f, 0.20f, 0.85f, 0.000f, 0.30f, 0, 0, 1, 11},
    {"Alloy", "ALLOY", "", 0.50f, 0.46f, 3.5f, 0.072f, 0.024f, 0.14f, 0, 0, 0, 3, 0, 0.90f, 0.90f, 0.86f, 0.45f, 0.48f, 0.52f, 0.016f, 0.40f, 0, 2, 0, 14},
    {"Signal", "SIGNAL", "OK", 0.50f, 0.50f, 3.2f, 0.048f, 0.022f, 0.16f, 0, 0, 0, 1, 0, 0.40f, 1.00f, 0.70f, 0.10f, 0.40f, 0.25f, 0.000f, 0.22f, 0, 0, 0, 9},
    {"Nova", "NOVA", "", 0.50f, 0.44f, 3.4f, 0.100f, 0.024f, 0.06f, 0, 0, 0, 3, 0, 1.00f, 0.92f, 0.72f, 1.00f, 0.55f, 0.15f, 0.010f, 0.55f, 0, 0, 0, 11},
    {"Circuit", "NODE", "X", 0.50f, 0.48f, 3.4f, 0.050f, 0.022f, 0.18f, 0, 0, 0, 1, 0, 0.55f, 1.00f, 0.78f, 0.15f, 0.55f, 0.40f, 0.000f, 0.24f, 0, 1, 0, 1},
    {"Aurora", "AURORA", "", 0.50f, 0.46f, 4.0f, 0.070f, 0.024f, 0.22f, 0, 0, 0, 1, 0, 0.75f, 0.95f, 1.00f, 0.65f, 0.35f, 1.00f, 0.000f, 0.62f, 0, 0, 0, 5},
    {"Stacked", "Styles", "", 0.50f, 0.46f, 3.5f, 0.110f, 0.030f, 0.00f, 0, 0, 0, 2, 0, 0.98f, 0.97f, 0.94f, 0.06f, 0.06f, 0.07f, 0.000f, 0.92f, 0, 0, 0, 0, 1},
    {"Plaque", "Style", "", 0.50f, 0.48f, 3.5f, 0.105f, 0.030f, 0.00f, 0, 0, 0, 2, 0, 0.06f, 0.10f, 0.32f, 0.95f, 0.74f, 0.16f, 0.000f, 0.90f, 0, 0, 0, 0, 2},
    {"Retro", "Retro", "TITLES", 0.50f, 0.46f, 3.6f, 0.096f, 0.034f, 0.02f, 0, 0, 0, 2, 0, 0.98f, 0.90f, 0.62f, 0.72f, 0.36f, 0.12f, 0.000f, 0.88f, 0, 0, 0, 0, 3},
    {"Joy", "Joy", "Time", 0.50f, 0.46f, 3.2f, 0.078f, 0.092f, 0.00f, 0, 0, 0, 8, 0, 0.55f, 0.78f, 0.90f, 0.12f, 0.28f, 0.36f, 0.000f, 0.85f, 0, 0, 0, 0, 4},
    {"Cute", "CUTE", "", 0.50f, 0.48f, 3.0f, 0.120f, 0.030f, 0.00f, 0, 0, 0, 12, 0, 1.00f, 0.55f, 0.08f, 0.16f, 0.04f, 0.24f, 0.000f, 0.70f, 0, 0, 0, 0, 5},
    {"Whisper", "Vintage", "WHISPERS", 0.50f, 0.44f, 3.6f, 0.072f, 0.058f, 0.00f, 0, 0, 0, 2, 0, 0.96f, 0.96f, 0.96f, 0.20f, 0.20f, 0.22f, 0.000f, 0.86f, 0, 0, 0, 0, 6},
    {"Metal", "vintage", "FILMS", 0.50f, 0.44f, 3.6f, 0.090f, 0.050f, 0.00f, 0, 0, 0, 2, 0, 0.93f, 0.93f, 0.95f, 0.35f, 0.35f, 0.38f, 0.000f, 0.90f, 0, 0, 0, 0, 7},
    {"Span", "SPAN", "", 0.50f, 0.48f, 3.5f, 0.052f, 0.024f, 0.58f, 0, 0, 0, 10, 0, 0.94f, 0.96f, 1.00f, 0.70f, 0.86f, 1.00f, 0.000f, 0.00f, 0, 0, 0, 0, 8},
    {"SciFi", "MOTION", "SCI-FI", 0.50f, 0.48f, 3.6f, 0.050f, 0.024f, 0.18f, 0, 0, 1, 11, 0, 0.82f, 0.94f, 1.00f, 0.28f, 0.72f, 1.00f, 0.000f, 0.40f, 3, 0, 0, 0, 9},
};

static const int kTitleKinds = 8 + (int)(sizeof(kTitleMore) / sizeof(kTitleMore[0]));

static const char* TitleKindName(int kind) {
    static const char* names[] = {"Center", "Upper", "Lower", "Credits", "Side", "Corner", "Bar", "Closing"};
    if (kind >= 0 && kind < 8) return names[kind];
    if (kind >= 8 && kind < kTitleKinds) return kTitleMore[kind - 8].name;
    return "Title";
}

static void TitleLook(TitleCard& t) {
    if (t.kind >= 8 && t.kind < kTitleKinds) {
        const TitleRecipe& r = kTitleMore[t.kind - 8];
        t.fill[0] = r.fr; t.fill[1] = r.fg; t.fill[2] = r.fb;
        t.edge[0] = r.er; t.edge[1] = r.eg; t.edge[2] = r.eb;
        t.edgeAmt = r.edgeAmt;
        t.shade = r.shade;
        t.face = r.face;
        t.scriptLine = r.script;
        return;
    }
    t.fill[0] = 0.96f; t.fill[1] = 0.91f; t.fill[2] = 0.78f;
    t.edge[0] = 0.10f; t.edge[1] = 0.07f; t.edge[2] = 0.04f;
    t.edgeAmt = 0.010f;
    t.shade = 0.46f;
    t.face = 0;
    t.scriptLine = 0;
    switch (t.kind) {
    case 0: t.face = 3; t.shade = 0.40f; break;
    case 1: t.face = 0; t.edgeAmt = 0.008f; break;
    case 2:
        t.fill[0] = t.fill[1] = t.fill[2] = 1.0f;
        t.edge[0] = t.edge[1] = t.edge[2] = 0.02f;
        t.face = 1; t.shade = 0.28f; t.edgeAmt = 0.0f; t.scriptLine = 1;
        break;
    case 3: t.face = 0; t.scriptLine = 1; t.shade = 0.38f; t.edgeAmt = 0.008f; break;
    case 4: t.face = 0; break;
    case 5:
        t.fill[0] = t.fill[1] = t.fill[2] = 1.0f;
        t.edge[0] = t.edge[1] = t.edge[2] = 0.02f;
        t.face = 1; t.shade = 0.40f; t.edgeAmt = 0.016f;
        break;
    case 6:
        t.fill[0] = t.fill[1] = t.fill[2] = 1.0f;
        t.face = 1; t.shade = 0.0f; t.edgeAmt = 0.0f;
        break;
    case 7:
        t.fill[0] = 0.98f; t.fill[1] = 0.84f; t.fill[2] = 0.32f;
        t.edge[0] = 0.16f; t.edge[1] = 0.07f; t.edge[2] = 0.02f;
        t.face = 3; t.shade = 0.42f; t.edgeAmt = 0.012f;
        break;
    default: break;
    }
}

static void TitleDefaults(TitleCard& t) {
    TitleLook(t);
    if (t.kind >= 8 && t.kind < kTitleKinds) {
        const TitleRecipe& r = kTitleMore[t.kind - 8];
        t.text = r.text;
        t.sub = r.sub;
        t.x = r.x;
        t.y = r.y;
        t.duration = r.dur;
        return;
    }
    t.text = "Title";
    t.sub.clear();
    t.x = 0.5f;
    t.y = 0.46f;
    t.duration = 4.0f;
    switch (t.kind) {
    case 1: t.text = "Headline"; t.y = 0.16f; break;
    case 2: t.text = "Name"; t.sub = "Role"; t.y = 0.82f; break;
    case 3: t.text = "Name"; t.sub = "A film by"; t.y = 0.58f; t.duration = 6.0f; break;
    case 4: t.text = "Chapter"; t.x = 0.16f; t.y = 0.50f; break;
    case 5: t.text = "Note"; t.x = 0.14f; t.y = 0.12f; break;
    case 6: t.text = "Title"; t.sub = "Subtitle"; t.y = 0.88f; break;
    case 7: t.text = "The End"; t.y = 0.46f; t.duration = 5.0f; break;
    default: break;
    }
}

struct TitlePlace {
    float size = 48.0f;
    float subSize = 28.0f;
    int align = 0;
    bool bar = false;
    bool subAbove = false;
    float track = 0.0f;
    int rule = 0;
    int frame = 0;
    int ghost = 0;
    int motif = 0;
    int look = 0;
};

static TitlePlace TitlePlaceOf(int kind, float frameH) {
    TitlePlace p;
    if (frameH < 40.0f) frameH = 40.0f;
    p.size = frameH * 0.098f;
    p.subSize = frameH * 0.038f;
    if (kind >= 8 && kind < kTitleKinds) {
        const TitleRecipe& r = kTitleMore[kind - 8];
        p.size = frameH * r.sizeK;
        p.subSize = frameH * r.subK;
        p.track = r.track;
        p.align = r.align;
        p.bar = r.bar != 0;
        p.subAbove = r.above != 0;
        p.rule = r.rule;
        p.frame = r.frame;
        p.ghost = r.ghost;
        p.motif = r.motif;
        p.look = r.look;
    }
    switch (kind) {
    case 1: p.size = frameH * 0.062f; p.track = 0.045f; break;
    case 2: p.size = frameH * 0.048f; p.subSize = frameH * 0.032f; p.bar = true; break;
    case 3: p.size = frameH * 0.046f; p.subSize = frameH * 0.034f; p.subAbove = true; break;
    case 4: p.align = 1; p.size = frameH * 0.058f; break;
    case 5: p.align = 1; p.size = frameH * 0.030f; break;
    case 6: p.size = frameH * 0.044f; p.subSize = frameH * 0.026f; p.bar = true; break;
    case 7: p.size = frameH * 0.086f; break;
    default: break;
    }
    if (p.size < 14.0f) p.size = 14.0f;
    if (p.subSize < 12.0f) p.subSize = 12.0f;
    return p;
}

static void SoftPlate(uint8_t* canvas, int cw, int ch, float x0, float y0, float x1, float y1, float feather,
                      unsigned char cr, unsigned char cg, unsigned char cb, float alpha) {
    if (!canvas || alpha < 0.004f) return;
    if (x1 < x0) { float s = x0; x0 = x1; x1 = s; }
    if (y1 < y0) { float s = y0; y0 = y1; y1 = s; }
    if (feather < 1.0f) feather = 1.0f;
    int ix0 = (int)std::floor(x0 - feather);
    int iy0 = (int)std::floor(y0 - feather);
    int ix1 = (int)std::ceil(x1 + feather);
    int iy1 = (int)std::ceil(y1 + feather);
    for (int y = iy0; y < iy1; y++) {
        if (y < 0 || y >= ch) continue;
        for (int x = ix0; x < ix1; x++) {
            if (x < 0 || x >= cw) continue;
            float px = (float)x + 0.5f;
            float py = (float)y + 0.5f;
            float dx = 0.0f;
            float dy = 0.0f;
            if (px < x0) dx = x0 - px;
            else if (px > x1) dx = px - x1;
            if (py < y0) dy = y0 - py;
            else if (py > y1) dy = py - y1;
            float dist = std::sqrt(dx * dx + dy * dy);
            if (dist >= feather) continue;
            float k = 1.0f - dist / feather;
            k = k * k * (3.0f - 2.0f * k);
            BlendPixel(canvas + ((size_t)y * (size_t)cw + (size_t)x) * 4, cr, cg, cb, alpha * k);
        }
    }
}

static void BurnSubtitles(uint8_t* canvas, int cw, int ch, float t) {
    std::vector<int> ids;
    ActiveSubs(t, ids);
    if (ids.empty() || fontAtlas.empty()) return;
    ImFont* font = subtitleFont ? subtitleFont : ImGui::GetFont();
    if (!font) return;
    float size = std::max(18.0f, ch * 0.048f) * std::max(0.3f, subStyle.fontScale);
    float maxW = cw * 0.82f;
    float lineH = size * 1.18f;
    float yBottom = ch - ch * 0.07f;
    unsigned char tr = (unsigned char)(Clamp01(subStyle.text[0]) * 255);
    unsigned char tg = (unsigned char)(Clamp01(subStyle.text[1]) * 255);
    unsigned char tb = (unsigned char)(Clamp01(subStyle.text[2]) * 255);
    unsigned char br = (unsigned char)(Clamp01(subStyle.edge[0]) * 255);
    unsigned char bgc = (unsigned char)(Clamp01(subStyle.edge[1]) * 255);
    unsigned char bb = (unsigned char)(Clamp01(subStyle.edge[2]) * 255);
    float edge = subStyle.border ? std::max(1.0f, subStyle.borderPx * (size / 42.0f)) : 0.0f;
    for (int n = (int)ids.size() - 1; n >= 0; n--) {
        std::vector<std::string> lines;
        WrapBalanced(font, size, subs[ids[n]].text, maxW, lines);
        if (lines.empty()) continue;
        float blockH = lineH * (float)lines.size();
        float y = yBottom - blockH;
        if (subStyle.background) {
            float widest = 0;
            for (const auto& ln : lines) widest = std::max(widest, TextWidth(font, size, ln));
            float x0 = (cw - widest) * 0.5f - size * 0.35f;
            float y0 = y - size * 0.15f;
            float x1 = (cw + widest) * 0.5f + size * 0.35f;
            float y1 = y + blockH + size * 0.2f;
            unsigned char bgr = (unsigned char)(Clamp01(subStyle.bg[0]) * 255);
            unsigned char bgg = (unsigned char)(Clamp01(subStyle.bg[1]) * 255);
            unsigned char bgb = (unsigned char)(Clamp01(subStyle.bg[2]) * 255);
            SoftPlate(canvas, cw, ch, x0, y0, x1, y1, size * 0.16f, bgr, bgg, bgb, Clamp01(subStyle.bgAlpha));
        }
        for (const auto& raw : lines) {
            std::string ln = HasHebrew(raw) ? ReverseUtf8(raw) : raw;
            float x = (cw - TextWidth(font, size, ln)) * 0.5f;
            DrawTextLine(canvas, cw, ch, font, size, x, y, ln, tr, tg, tb, br, bgc, bb, edge);
            y += lineH;
        }
        yBottom -= blockH + size * 0.35f;
    }
}

static void TurnedBounds(float x0, float y0, float x1, float y1, float pivotX, float pivotY, float cs, float sn,
                         int& ix0, int& iy0, int& ix1, int& iy1) {
    float xs[4] = {x0, x1, x1, x0};
    float ys[4] = {y0, y0, y1, y1};
    float minx = xs[0], maxx = xs[0], miny = ys[0], maxy = ys[0];
    for (int i = 0; i < 4; i++) {
        float dx = xs[i] - pivotX;
        float dy = ys[i] - pivotY;
        float rx = pivotX + dx * cs - dy * sn;
        float ry = pivotY + dx * sn + dy * cs;
        if (rx < minx) minx = rx;
        if (rx > maxx) maxx = rx;
        if (ry < miny) miny = ry;
        if (ry > maxy) maxy = ry;
    }
    ix0 = (int)std::floor(minx);
    iy0 = (int)std::floor(miny);
    ix1 = (int)std::ceil(maxx);
    iy1 = (int)std::ceil(maxy);
}

static void FillBar(uint8_t* canvas, int cw, int ch, int x0, int y0, int x1, int y1, float alpha,
                    float pivotX = 0.0f, float pivotY = 0.0f, float rad = 0.0f) {
    if (!canvas || alpha <= 0.01f) return;
    if (std::fabs(rad) <= 0.0008f) {
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 > cw) x1 = cw;
        if (y1 > ch) y1 = ch;
        for (int y = y0; y < y1; y++) {
            uint8_t* row = canvas + ((size_t)y * (size_t)cw) * 4;
            for (int x = x0; x < x1; x++) {
                uint8_t* d = row + (size_t)x * 4;
                d[0] = (uint8_t)std::lround(8 * alpha + d[0] * (1.0f - alpha));
                d[1] = (uint8_t)std::lround(10 * alpha + d[1] * (1.0f - alpha));
                d[2] = (uint8_t)std::lround(14 * alpha + d[2] * (1.0f - alpha));
            }
        }
        return;
    }
    float fx0 = (float)x0, fy0 = (float)y0, fx1 = (float)x1, fy1 = (float)y1;
    if (fx1 < fx0) { float s = fx0; fx0 = fx1; fx1 = s; }
    if (fy1 < fy0) { float s = fy0; fy0 = fy1; fy1 = s; }
    float cs = std::cos(rad);
    float sn = std::sin(rad);
    int ix0, iy0, ix1, iy1;
    TurnedBounds(fx0, fy0, fx1, fy1, pivotX, pivotY, cs, sn, ix0, iy0, ix1, iy1);
    ix0 -= 2; iy0 -= 2; ix1 += 2; iy1 += 2;
    for (int y = iy0; y < iy1; y++) {
        if (y < 0 || y >= ch) continue;
        for (int x = ix0; x < ix1; x++) {
            if (x < 0 || x >= cw) continue;
            float px = (float)x + 0.5f;
            float py = (float)y + 0.5f;
            float dx = (px - pivotX) * cs + (py - pivotY) * sn;
            float dy = -(px - pivotX) * sn + (py - pivotY) * cs;
            float lx = pivotX + dx;
            float ly = pivotY + dy;
            float inset = std::min(std::min(lx - fx0, fx1 - lx), std::min(ly - fy0, fy1 - ly));
            float cov = SoftCover(inset, 1.25f);
            if (cov <= 0.004f) continue;
            float a = alpha * cov;
            uint8_t* d = canvas + ((size_t)y * (size_t)cw + (size_t)x) * 4;
            d[0] = (uint8_t)std::lround(8 * a + d[0] * (1.0f - a));
            d[1] = (uint8_t)std::lround(10 * a + d[1] * (1.0f - a));
            d[2] = (uint8_t)std::lround(14 * a + d[2] * (1.0f - a));
        }
    }
}

static ImFont* FaceFont(int face) {
    ImFont* chosen = nullptr;
    if (face == 1) chosen = titleSans ? titleSans : subtitleFont;
    else if (face == 2) chosen = titleScript ? titleScript : titleSerif;
    else if (face == 3) chosen = titleBold ? titleBold : titleSerif;
    else if (face >= 4 && face < kFaceCount) chosen = titleMore[face - 4];
    else chosen = titleSerif;
    if (!chosen && face >= 4) {
        if (face == 4 || face == 5 || face == 14 || face == 15 || face == 18 || face == 22 || face == 26 || face == 28)
            chosen = titleBold ? titleBold : titleSans;
        else if (face == 10 || face == 19 || face == 20) chosen = titleSerif;
        else if (face == 7 || face == 8 || face == 9 || face == 12
                 || face == 16 || face == 17 || face == 21 || face == 23 || face == 24 || face == 25 || face == 27)
            chosen = titleScript ? titleScript : titleSerif;
        else chosen = titleSans;
    }
    if (!chosen) chosen = subtitleFont ? subtitleFont : ImGui::GetFont();
    return chosen;
}

static const ImFontGlyph* GlyphIn(ImFont* font, unsigned cp) {
    if (!font) return nullptr;
    const ImFontGlyph* g = font->FindGlyph((ImWchar)cp);
    if (g && g->Codepoint == (ImWchar)cp) return g;
    return nullptr;
}

static ImFont* FaceHebrew(int face) {
    if (face == 1 || face == 6 || face == 11 || face == 13) return titleSans ? titleSans : subtitleFont;
    if (face == 2 || face == 7 || face == 8 || face == 9 || face == 12
        || face == 16 || face == 17 || face == 21 || face == 23 || face == 24 || face == 25 || face == 27)
        return titleScriptHe ? titleScriptHe : subtitleFont;
    if (face == 3 || face == 4 || face == 5 || face == 14 || face == 15 || face == 18 || face == 22 || face == 26 || face == 28)
        return titleBoldHe ? titleBoldHe : titleSerifHe;
    return titleSerifHe ? titleSerifHe : subtitleFont;
}

static const char* FaceName(int face) {
    static const char* names[] = {
        "Serif", "Sans", "Script", "Bold",
        "Impact", "Black", "Mono", "Marker", "Comic", "Print", "Thin", "Future", "Round", "Console",
        "Deco", "Playbill", "Jokerman", "Bubble", "Stencil", "Papyrus", "Blackletter", "Vivaldi",
        "Cooper", "Curlz", "Brush", "Chiller", "Showcard", "Magneto", "Wide"
    };
    if (face < 0 || face >= kFaceCount) return "Serif";
    return names[face];
}

static ImFont* FaceLoaded(int face) {
    if (face == 1) return titleSans;
    if (face == 2) return titleScript;
    if (face == 3) return titleBold;
    if (face >= 4 && face < kFaceCount) return titleMore[face - 4];
    return titleSerif;
}

static void DrawFacePicker(int& face) {
    if (face < 0 || face >= kFaceCount) face = 0;
    ImGui::TextUnformatted("Face");
    const float rowH = 48.0f;
    const float boxH = 280.0f;
    float boxW = ImGui::GetContentRegionAvail().x;
    if (boxW < 220.0f) boxW = 220.0f;
    ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##facebox", ImVec2(boxW, boxH));
    const bool hot = ImGui::IsItemHovered() || ImGui::IsMouseHoveringRect(origin, ImVec2(origin.x + boxW, origin.y + boxH), false);
    const float contentH = rowH * (float)kFaceCount;
    float maxScroll = contentH - boxH;
    if (maxScroll < 0.0f) maxScroll = 0.0f;
    static float scroll = 0.0f;
    static int shownFace = -1;
    static bool dragList = false;
    static bool dragBar = false;
    static float dragY = 0.0f;
    static float dragScroll = 0.0f;
    if (shownFace != face) {
        float ySel = (float)face * rowH;
        if (ySel < scroll) scroll = ySel;
        else if (ySel + rowH > scroll + boxH) scroll = ySel + rowH - boxH;
        shownFace = face;
    }
    if (hot && !dragBar) scroll -= ImGui::GetIO().MouseWheel * rowH * 3.0f;
    ImVec2 mouse = ImGui::GetMousePos();
    ImVec2 boxMax(origin.x + boxW, origin.y + boxH);
    bool onBar = mouse.x >= boxMax.x - 12.0f && mouse.x <= boxMax.x && mouse.y >= origin.y && mouse.y < boxMax.y;
    if (hot && ImGui::IsMouseClicked(0)) {
        dragY = mouse.y;
        dragScroll = scroll;
        if (onBar) dragBar = true;
        else dragList = true;
    }
    if (!ImGui::IsMouseDown(0)) {
        if (dragList && std::fabs(mouse.y - dragY) < 4.0f && mouse.y >= origin.y && mouse.y < boxMax.y) {
            int row = (int)((mouse.y - origin.y + scroll) / rowH);
            if (row >= 0 && row < kFaceCount) face = row;
        }
        dragList = false;
        dragBar = false;
    } else if (dragBar && maxScroll > 0.0f) {
        float trackH = boxH - 6.0f;
        float thumbH = trackH * (boxH / contentH);
        if (thumbH < 18.0f) thumbH = 18.0f;
        if (thumbH > trackH) thumbH = trackH;
        float u = (mouse.y - origin.y - thumbH * 0.5f) / (trackH - thumbH);
        if (u < 0.0f) u = 0.0f;
        if (u > 1.0f) u = 1.0f;
        scroll = u * maxScroll;
    } else if (dragList) {
        scroll = dragScroll - (mouse.y - dragY);
    }
    if (scroll < 0.0f) scroll = 0.0f;
    if (scroll > maxScroll) scroll = maxScroll;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(origin, boxMax, IM_COL32(16, 16, 20, 255));
    dl->AddRect(origin, boxMax, IM_COL32(78, 78, 90, 255));
    dl->PushClipRect(ImVec2(origin.x + 1.0f, origin.y + 1.0f), ImVec2(boxMax.x - 12.0f, boxMax.y - 1.0f), true);
    ImFont* ui = ImGui::GetFont();
    float uiSize = ui ? ui->FontSize : 18.0f;
    int first = (int)(scroll / rowH) - 1;
    if (first < 0) first = 0;
    int last = first + (int)(boxH / rowH) + 3;
    if (last > kFaceCount) last = kFaceCount;
    for (int i = first; i < last; i++) {
        float y = origin.y + (float)i * rowH - scroll;
        if (i == face)
            dl->AddRectFilled(ImVec2(origin.x + 1.0f, y), ImVec2(boxMax.x - 12.0f, y + rowH), IM_COL32(32, 72, 128, 255));
        else if ((i & 1) == 0)
            dl->AddRectFilled(ImVec2(origin.x + 1.0f, y), ImVec2(boxMax.x - 12.0f, y + rowH), IM_COL32(26, 26, 32, 255));
    }
    for (int i = first; i < last; i++) {
        float y = origin.y + (float)i * rowH - scroll;
        ImFont* show = FaceFont(i);
        if (show)
            dl->AddText(show, 26.0f, ImVec2(origin.x + 8.0f, y + 8.0f), IM_COL32(255, 255, 255, 255), "Ag");
        if (ui)
            dl->AddText(ui, uiSize, ImVec2(origin.x + 84.0f, y + (rowH - uiSize) * 0.5f), IM_COL32(255, 255, 255, 255), FaceName(i));
    }
    dl->PopClipRect();
    if (maxScroll > 0.0f) {
        float trackH = boxH - 6.0f;
        float thumbH = trackH * (boxH / contentH);
        if (thumbH < 18.0f) thumbH = 18.0f;
        if (thumbH > trackH) thumbH = trackH;
        float thumbY = origin.y + 3.0f + (trackH - thumbH) * (scroll / maxScroll);
        dl->AddRectFilled(ImVec2(boxMax.x - 8.0f, origin.y + 3.0f), ImVec2(boxMax.x - 3.0f, boxMax.y - 3.0f), IM_COL32(36, 36, 42, 255));
        dl->AddRectFilled(ImVec2(boxMax.x - 8.0f, thumbY), ImVec2(boxMax.x - 3.0f, thumbY + thumbH), IM_COL32(186, 186, 196, 255));
    }
}

static const ImFontGlyph* TakeGlyph(int face, unsigned cp, ImFont*& used) {
    used = nullptr;
    ImFont* primary = FaceFont(face);
    if (const ImFontGlyph* g = GlyphIn(primary, cp)) { used = primary; return g; }
    ImFont* hebrew = FaceHebrew(face);
    if (hebrew && hebrew != primary) {
        if (const ImFontGlyph* g = GlyphIn(hebrew, cp)) { used = hebrew; return g; }
    }
    ImFont* fb = subtitleFont ? subtitleFont : ImGui::GetFont();
    if (!fb) return nullptr;
    used = fb;
    if (const ImFontGlyph* g = GlyphIn(fb, cp)) return g;
    return fb->FindGlyph((ImWchar)cp);
}

static float TitleWidth(int face, float size, const std::string& text, float track) {
    if (!FaceFont(face) || text.empty() || size < 1.0f) return 0.0f;
    const char* p = text.c_str();
    float x = 0.0f;
    bool gap = false;
    while (*p) {
        unsigned cp = DecodeUtf8(p);
        ImFont* used = nullptr;
        const ImFontGlyph* g = TakeGlyph(face, cp, used);
        if (!g || !used || used->FontSize < 1.0f) { x += size * 0.5f; gap = true; continue; }
        if (gap) x += track * size;
        gap = true;
        x += g->AdvanceX * (size / used->FontSize);
    }
    return x;
}

static float SoftCover(float inset, float aa) {
    if (aa < 0.05f || inset >= aa) return 1.0f;
    float t = (inset + aa) / (aa * 2.0f);
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return t * t * (3.0f - 2.0f * t);
}

static void StampTurned(uint8_t* canvas, int cw, int ch, const ImFontGlyph* glyph,
                        float x0, float y0, float x1, float y1,
                        unsigned char cr, unsigned char cg, unsigned char cb, float opacity,
                        float pivotX, float pivotY, float rad) {
    if (!glyph || fontAtlas.empty() || x1 <= x0 || y1 <= y0 || opacity < 0.004f) return;
    float cs = std::cos(rad);
    float sn = std::sin(rad);
    float xs[4] = {x0, x1, x1, x0};
    float ys[4] = {y0, y0, y1, y1};
    float minx = xs[0], maxx = xs[0], miny = ys[0], maxy = ys[0];
    for (int i = 0; i < 4; i++) {
        float dx = xs[i] - pivotX;
        float dy = ys[i] - pivotY;
        float rx = pivotX + dx * cs - dy * sn;
        float ry = pivotY + dx * sn + dy * cs;
        if (rx < minx) minx = rx;
        if (rx > maxx) maxx = rx;
        if (ry < miny) miny = ry;
        if (ry > maxy) maxy = ry;
    }
    int ix0 = (int)std::floor(minx) - 2;
    int iy0 = (int)std::floor(miny) - 2;
    int ix1 = (int)std::ceil(maxx) + 2;
    int iy1 = (int)std::ceil(maxy) + 2;
    float gw = x1 - x0;
    float gh = y1 - y0;
    for (int y = iy0; y < iy1; y++) {
        if (y < 0 || y >= ch) continue;
        for (int x = ix0; x < ix1; x++) {
            if (x < 0 || x >= cw) continue;
            float px = (float)x + 0.5f;
            float py = (float)y + 0.5f;
            float dx = (px - pivotX) * cs + (py - pivotY) * sn;
            float dy = -(px - pivotX) * sn + (py - pivotY) * cs;
            float lx = pivotX + dx;
            float ly = pivotY + dy;
            float inset = std::min(std::min(lx - x0, x1 - lx), std::min(ly - y0, y1 - ly));
            if (inset <= -1.15f) continue;
            float cov = SoftCover(inset, 1.15f);
            if (cov <= 0.004f) continue;
            float u = (lx - x0) / gw;
            float v = (ly - y0) / gh;
            if (u < 0.0f) u = 0.0f;
            if (v < 0.0f) v = 0.0f;
            if (u > 1.0f) u = 1.0f;
            if (v > 1.0f) v = 1.0f;
            float ax = (glyph->U0 + u * (glyph->U1 - glyph->U0)) * (float)fontAtlasW;
            float ay = (glyph->V0 + v * (glyph->V1 - glyph->V0)) * (float)fontAtlasH;
            float minX = glyph->U0 * (float)fontAtlasW + 0.5f;
            float maxX = glyph->U1 * (float)fontAtlasW - 0.5f;
            float minY = glyph->V0 * (float)fontAtlasH + 0.5f;
            float maxY = glyph->V1 * (float)fontAtlasH - 0.5f;
            if (maxX < minX) { minX = maxX = (minX + maxX) * 0.5f; }
            if (maxY < minY) { minY = maxY = (minY + maxY) * 0.5f; }
            if (ax < minX) ax = minX;
            if (ax > maxX) ax = maxX;
            if (ay < minY) ay = minY;
            if (ay > maxY) ay = maxY;
            float fill = AtlasAlpha(ax, ay) * cov;
            if (fill < 0.004f) continue;
            BlendPixel(canvas + ((size_t)y * (size_t)cw + (size_t)x) * 4, cr, cg, cb, fill * opacity);
        }
    }
}

struct LetterMove {
    float ox = 0.0f;
    float oy = 0.0f;
    float scale = 1.0f;
    float aspect = 1.0f;
    float rot = 0.0f;
    float alpha = 1.0f;
};

struct LetterAnim {
    int kind = -1;
    float local = 0.0f;
    float dur = 1.0f;
    float speed = 1.0f;
    int fadeOut = 1;
    float zoom = 1.0f;
    float spin = 0.0f;
    float lineW = 0.0f;
};

static const LetterAnim* gLetters = nullptr;

static float LetterHash(int i, int salt) {
    unsigned n = (unsigned)(i * 131 + salt * 17 + 3) * 747796405u;
    n = (n ^ (n >> 13)) * 2246822519u;
    n ^= n >> 16;
    return (n & 65535) / 65535.0f;
}

static LetterMove LetterAt(const LetterAnim& a, int index, int count, float xInLine, float size) {
    LetterMove g;
    if (count < 1) count = 1;
    if (size < 1.0f) size = 1.0f;
    float span = a.dur < 0.05f ? 0.05f : a.dur;
    float local = a.local;
    if (local < 0.0f) local = 0.0f;
    if (local > span) local = span;
    float spd = a.speed;
    if (spd < 0.25f) spd = 0.25f;
    if (spd > 3.0f) spd = 3.0f;
    float tail = 0.0f;
    if (a.fadeOut) {
        tail = span * 0.24f;
        if (tail < 0.15f) tail = 0.15f;
        if (tail > span * 0.42f) tail = span * 0.42f;
    }
    float intro = (span - tail) / spd;
    if (intro < 0.18f) intro = 0.18f;
    if (intro > span - tail) intro = std::max(0.08f, span - tail);
    float h = LetterHash(index, a.kind);
    float h2 = LetterHash(index, a.kind + 11);
    float travel = a.zoom;
    if (travel < 0.2f) travel = 0.2f;
    if (travel > 2.5f) travel = 2.5f;
    bool scattered = (a.kind == 19 || a.kind == 20 || a.kind == 24 || a.kind == 26 || a.kind == 29);
    float order = scattered ? h : (count < 2 ? 0.0f : (float)index / (float)(count - 1));
    float delay = order * intro * 0.62f;
    float len = intro * 0.38f;
    if (delay + len > intro) delay = std::max(0.0f, intro - len);
    float u = 0.0f;
    if (local >= delay + len) u = 1.0f;
    else if (local > delay) u = (local - delay) / len;
    float e = EaseOutCubic(u);
    if (a.kind == 19) {
        float lock = delay + len;
        if (local >= lock) g.alpha = 1.0f;
        else {
            float rate = 1.35f + h * 1.15f;
            float ph = local * rate + h * 4.7f;
            ph -= std::floor(ph);
            float duty = 0.12f + 0.78f * (lock > 0.001f ? local / lock : 1.0f);
            g.alpha = ph < duty ? 1.0f : 0.08f;
            g.rot = (h2 - 0.5f) * a.spin * (1.0f - g.alpha);
        }
    } else if (a.kind == 20) {
        float ang = h * 6.2831853f;
        float dist = size * (3.4f + h2 * 4.8f) * travel;
        g.ox = std::cos(ang) * dist * (1.0f - e);
        g.oy = std::sin(ang) * dist * (1.0f - e);
        g.scale = 0.35f + 0.65f * e;
        g.alpha = 0.05f + 0.95f * e;
        g.rot = (h2 - 0.5f) * 2.0f * a.spin * (1.0f - e);
    } else if (a.kind == 21) {
        float step = intro / (float)count;
        if (step < 0.04f) step = 0.04f;
        float t0 = step * (float)index;
        float lu = (local - t0) / (step * 0.8f);
        if (lu < 0.0f) lu = 0.0f;
        if (lu > 1.0f) lu = 1.0f;
        g.alpha = lu;
        g.oy = (1.0f - lu) * size * 0.18f * travel;
    } else if (a.kind == 22) {
        g.oy = -size * (1.15f + h * 0.35f) * travel * (1.0f - e);
        g.alpha = e;
    } else if (a.kind == 23) {
        g.scale = e;
        float turn = std::fabs(a.spin) < 1.0f ? 140.0f : a.spin;
        g.rot = (h < 0.5f ? -1.0f : 1.0f) * turn * (1.0f - e);
        g.alpha = e < 0.04f ? 0.0f : e;
    } else if (a.kind == 24) {
        float b = EaseOutBack(u);
        g.oy = -size * (2.2f + h2 * 2.4f) * travel * (1.0f - b);
        g.alpha = u < 0.03f ? 0.0f : 1.0f;
        g.rot = (h - 0.5f) * a.spin * (1.0f - e);
    } else if (a.kind == 25) {
        float from = a.lineW * 0.5f - xInLine;
        g.ox = from * (1.0f - e);
        g.scale = 0.72f + 0.28f * e;
        g.alpha = 0.15f + 0.85f * e;
        g.rot = (h - 0.5f) * a.spin * (1.0f - e);
    } else if (a.kind == 26) {
        float b = EaseOutBack(u);
        if (b < 0.0f) b = 0.0f;
        g.scale = b;
        g.alpha = u < 0.04f ? 0.0f : 1.0f;
    } else if (a.kind == 27) {
        float wobble = std::sin((1.0f - e) * 9.424777f + (float)index * 0.85f);
        g.oy = wobble * size * 0.72f * travel * (1.0f - e);
        g.alpha = 0.15f + 0.85f * e;
    } else if (a.kind == 28) {
        g.aspect = e;
        g.alpha = e < 0.06f ? 0.0f : 1.0f;
    } else if (a.kind == 29) {
        g.ox = (h * a.lineW - xInLine) * (1.0f - e);
        g.alpha = 0.25f + 0.75f * e;
    } else if (a.kind == 30) {
        float side = (index & 1) ? 1.0f : -1.0f;
        g.ox = side * size * (3.6f + h2 * 2.2f) * travel * (1.0f - e);
        g.alpha = e;
    }
    if (g.scale < 0.0f) g.scale = 0.0f;
    if (g.alpha < 0.0f) g.alpha = 0.0f;
    if (g.alpha > 1.0f) g.alpha = 1.0f;
    return g;
}

static void StampFlex(uint8_t* canvas, int cw, int ch, const ImFontGlyph* glyph,
                      float x0, float y0, float x1, float y1,
                      unsigned char cr, unsigned char cg, unsigned char cb, float opacity,
                      float pivotX, float pivotY, float titleRad, float letterRad) {
    if (std::fabs(letterRad) < 0.0008f) {
        if (std::fabs(titleRad) > 0.0008f)
            StampTurned(canvas, cw, ch, glyph, x0, y0, x1, y1, cr, cg, cb, opacity, pivotX, pivotY, titleRad);
        else
            StampGlyph(canvas, cw, ch, glyph, x0, y0, x1, y1, cr, cg, cb, 0, 0, 0, 0.0f, opacity);
        return;
    }
    if (!glyph || fontAtlas.empty() || x1 <= x0 || y1 <= y0 || opacity < 0.004f) return;
    float pcx = (x0 + x1) * 0.5f;
    float pcy = (y0 + y1) * 0.5f;
    float csL = std::cos(letterRad), snL = std::sin(letterRad);
    float csT = std::cos(titleRad), snT = std::sin(titleRad);
    bool title = std::fabs(titleRad) > 0.0008f;
    float minx = 1e9f, maxx = -1e9f, miny = 1e9f, maxy = -1e9f;
    float xs[4] = {x0, x1, x1, x0};
    float ys[4] = {y0, y0, y1, y1};
    for (int i = 0; i < 4; i++) {
        float dx = xs[i] - pcx, dy = ys[i] - pcy;
        float lx = pcx + dx * csL - dy * snL;
        float ly = pcy + dx * snL + dy * csL;
        float rx = lx, ry = ly;
        if (title) {
            dx = lx - pivotX; dy = ly - pivotY;
            rx = pivotX + dx * csT - dy * snT;
            ry = pivotY + dx * snT + dy * csT;
        }
        if (rx < minx) minx = rx;
        if (rx > maxx) maxx = rx;
        if (ry < miny) miny = ry;
        if (ry > maxy) maxy = ry;
    }
    int ix0 = (int)std::floor(minx) - 2;
    int iy0 = (int)std::floor(miny) - 2;
    int ix1 = (int)std::ceil(maxx) + 2;
    int iy1 = (int)std::ceil(maxy) + 2;
    float gw = x1 - x0, gh = y1 - y0;
    for (int y = iy0; y < iy1; y++) {
        if (y < 0 || y >= ch) continue;
        for (int x = ix0; x < ix1; x++) {
            if (x < 0 || x >= cw) continue;
            float px = (float)x + 0.5f, py = (float)y + 0.5f;
            float lx = px, ly = py;
            if (title) {
                float dx = px - pivotX, dy = py - pivotY;
                lx = pivotX + dx * csT + dy * snT;
                ly = pivotY - dx * snT + dy * csT;
            }
            float dx = lx - pcx, dy = ly - pcy;
            float bx = pcx + dx * csL + dy * snL;
            float by = pcy - dx * snL + dy * csL;
            float inset = std::min(std::min(bx - x0, x1 - bx), std::min(by - y0, y1 - by));
            if (inset <= -1.15f) continue;
            float cov = SoftCover(inset, 1.15f);
            if (cov <= 0.004f) continue;
            float u = (bx - x0) / gw;
            float v = (by - y0) / gh;
            if (u < 0.0f) u = 0.0f;
            if (v < 0.0f) v = 0.0f;
            if (u > 1.0f) u = 1.0f;
            if (v > 1.0f) v = 1.0f;
            float ax = (glyph->U0 + u * (glyph->U1 - glyph->U0)) * (float)fontAtlasW;
            float ay = (glyph->V0 + v * (glyph->V1 - glyph->V0)) * (float)fontAtlasH;
            float minX = glyph->U0 * (float)fontAtlasW + 0.5f;
            float maxX = glyph->U1 * (float)fontAtlasW - 0.5f;
            float minY = glyph->V0 * (float)fontAtlasH + 0.5f;
            float maxY = glyph->V1 * (float)fontAtlasH - 0.5f;
            if (maxX < minX) { minX = maxX = (minX + maxX) * 0.5f; }
            if (maxY < minY) { minY = maxY = (minY + maxY) * 0.5f; }
            if (ax < minX) ax = minX;
            if (ax > maxX) ax = maxX;
            if (ay < minY) ay = minY;
            if (ay > maxY) ay = maxY;
            float fill = AtlasAlpha(ax, ay) * cov;
            if (fill < 0.004f) continue;
            BlendPixel(canvas + ((size_t)y * (size_t)cw + (size_t)x) * 4, cr, cg, cb, fill * opacity);
        }
    }
}

static void TitleBlit(uint8_t* canvas, int cw, int ch, int face, float size, float x, float y,
                      const std::string& text, float track, float grow,
                      unsigned char cr, unsigned char cg, unsigned char cb, float opacity,
                      float pivotX = 0.0f, float pivotY = 0.0f, float rad = 0.0f) {
    if (!FaceFont(face) || text.empty() || opacity < 0.004f) return;
    const char* p = text.c_str();
    int count = 0;
    for (const char* q = p; *q; ) { DecodeUtf8(q); count++; }
    bool gap = false;
    bool per = gLetters && gLetters->kind >= 19;
    float origin = x;
    int index = 0;
    while (*p) {
        unsigned cp = DecodeUtf8(p);
        ImFont* used = nullptr;
        const ImFontGlyph* glyph = TakeGlyph(face, cp, used);
        if (!glyph || !used || used->FontSize < 1.0f) { x += size * 0.5f; gap = true; index++; continue; }
        if (gap) x += track * size;
        gap = true;
        float scale = size / used->FontSize;
        float x0 = x + glyph->X0 * scale - grow;
        float y0 = y + glyph->Y0 * scale - grow;
        float x1 = x + glyph->X1 * scale + grow;
        float y1 = y + glyph->Y1 * scale + grow;
        float a = opacity;
        float lrad = 0.0f;
        if (per) {
            LetterMove lm = LetterAt(*gLetters, index, count, x - origin, size);
            a *= lm.alpha;
            float rcx = (x0 + x1) * 0.5f + lm.ox;
            float rcy = (y0 + y1) * 0.5f + lm.oy;
            float hw = (x1 - x0) * 0.5f * lm.scale * lm.aspect;
            float hh = (y1 - y0) * 0.5f * lm.scale;
            x0 = rcx - hw; y0 = rcy - hh; x1 = rcx + hw; y1 = rcy + hh;
            lrad = lm.rot * 0.01745329252f;
        }
        if (a >= 0.004f && x1 > x0 && y1 > y0)
            StampFlex(canvas, cw, ch, glyph, x0, y0, x1, y1, cr, cg, cb, a, pivotX, pivotY, rad, lrad);
        x += glyph->AdvanceX * scale;
        index++;
    }
}

static unsigned char UnitByte(float v) {
    if (v < 0.0f) v = 0.0f;
    if (v > 1.0f) v = 1.0f;
    return (unsigned char)std::lround(v * 255.0f);
}

struct InkStep {
    float ox, oy, grow, r, g, b, a;
};

static int TitleLookSteps(int look, float shade, const float* fill, const float* edge, InkStep* o, int cap) {
    int n = 0;
    float fr = fill ? fill[0] : 1.0f, fg = fill ? fill[1] : 1.0f, fb = fill ? fill[2] : 1.0f;
    float er = edge ? edge[0] : 0.0f, eg = edge ? edge[1] : 0.0f, eb = edge ? edge[2] : 0.0f;
    if (shade < 0.0f) shade = 0.0f;
    if (shade > 1.0f) shade = 1.0f;
    auto add = [&](float ox, float oy, float grow, float r, float g, float b, float a) {
        if (n >= cap || a < 0.012f) return;
        o[n].ox = ox; o[n].oy = oy; o[n].grow = grow;
        o[n].r = r; o[n].g = g; o[n].b = b; o[n].a = a;
        n++;
    };
    if (look == 1) {
        for (int i = 6; i >= 1; --i) add(-0.010f * i, 0.015f * i, 0.010f, 0.05f, 0.05f, 0.06f, shade);
        add(0, 0, 0.052f, 1, 1, 1, 1);
        add(0, 0, 0.024f, 0.07f, 0.07f, 0.08f, 1);
        add(0, 0, 0, fr, fg, fb, 1);
    } else if (look == 2) {
        for (int i = 6; i >= 1; --i) {
            float u = (float)i / 6.0f;
            add(0.016f * i, 0.012f * i, 0.004f, 0.55f + 0.35f * u, 0.16f + 0.28f * (1.0f - u), 0.10f, shade);
        }
        add(0, 0, 0.032f, er, eg, eb, 1);
        add(0, 0, 0.012f, 1.0f, 0.84f, 0.28f, 1);
        add(0, 0, 0, fr, fg, fb, 1);
    } else if (look == 3) {
        for (int i = 5; i >= 1; --i) add(0.008f * i, 0.018f * i, 0.008f, 0.62f, 0.28f, 0.10f, shade);
        add(0, 0, 0.020f, 0.48f, 0.22f, 0.08f, 1);
        add(0, 0, 0, fr, fg, fb, 1);
    } else if (look == 4) {
        add(0.055f, 0.072f, 0.016f, er * 0.65f, eg * 0.65f, eb * 0.65f, shade);
        add(0, 0, 0.058f, er, eg, eb, 1);
        add(0, 0, 0, fr, fg, fb, 1);
    } else if (look == 5) {
        add(0.028f, 0.046f, 0.010f, 0.12f, 0.04f, 0.16f, shade);
        add(0, 0, 0.072f, 0.16f, 0.04f, 0.26f, 1);
        add(0, 0, 0.034f, 1, 1, 1, 1);
        add(0, 0, 0, fr, fg, fb, 1);
    } else if (look == 6) {
        for (int i = 9; i >= 1; --i) add(0.020f * i, 0.015f * i, 0.002f, 0.16f, 0.16f, 0.18f, shade * 0.92f);
        add(0, 0, 0, fr, fg, fb, 1);
    } else if (look == 7) {
        for (int i = 8; i >= 1; --i) {
            float c = 0.22f + 0.50f * (1.0f - (float)i / 8.0f);
            add(0.013f * i, 0.011f * i, 0.003f, c, c, c + 0.02f, shade);
        }
        add(0, 0, 0.012f, 0.32f, 0.32f, 0.36f, 1);
        add(0, 0, 0, fr, fg, fb, 1);
    } else if (look == 8) {
        add(0, 0, 0, fr, fg, fb, 1);
    } else if (look == 9) {
        add(0, 0, 0.090f, er, eg, eb, 0.22f);
        add(0, 0, 0.052f, er, eg, eb, 0.48f);
        add(0, 0, 0.026f, er, eg, eb, 0.90f);
        add(0, 0, 0, fr, fg, fb, 1);
    }
    return n;
}

static void TitleFlareCpu(uint8_t* canvas, int cw, int ch, int face, float size, float x, float y, const std::string& text, float track, float fade) {
    float w = TitleWidth(face, size, text, track);
    if (w < 2.0f) return;
    float x0 = x - size * 0.45f;
    float x1 = x + w + size * 0.70f;
    float mid = y + size * 0.58f;
    float halo = size * 0.10f;
    if (halo < 2.0f) halo = 2.0f;
    int ix0 = (int)std::floor(x0);
    int ix1 = (int)std::ceil(x1);
    int iy0 = (int)std::floor(mid - halo);
    int iy1 = (int)std::ceil(mid + halo);
    for (int yy = iy0; yy < iy1; yy++) {
        if (yy < 0 || yy >= ch) continue;
        float dy = std::fabs((float)yy + 0.5f - mid) / halo;
        float a = (1.0f - dy);
        if (a < 0.0f) continue;
        a = a * a * fade;
        unsigned char cr = 210, cg = 232, cb = 255;
        if (dy < 0.18f) { cr = 255; cg = 255; cb = 255; a = fade; }
        for (int xx = ix0; xx < ix1; xx++) {
            if (xx < 0 || xx >= cw) continue;
            float u = ((float)xx - x0) / std::max(1.0f, x1 - x0);
            float edge = std::min(u, 1.0f - u);
            float fall = edge < 0.12f ? edge / 0.12f : 1.0f;
            BlendPixel(canvas + ((size_t)yy * (size_t)cw + (size_t)xx) * 4, cr, cg, cb, a * fall * 0.85f);
        }
    }
}

static void TitlePaintCpu(uint8_t* canvas, int cw, int ch, int face, float size, float x, float y,
                          const std::string& text, float track,
                          const float fill[3], const float edge[3], float edgeAmt, float shade,
                          float fade = 1.0f, float pivotX = 0.0f, float pivotY = 0.0f, float rad = 0.0f,
                          float shadeThick = 1.0f, int look = 0) {
    if (!canvas || text.empty() || size < 2.0f) return;
    if (shade < 0.0f) shade = 0.0f;
    if (shade > 1.0f) shade = 1.0f;
    if (fade < 0.0f) fade = 0.0f;
    if (fade > 1.0f) fade = 1.0f;
    if (fade < 0.004f) return;
    if (edgeAmt < 0.0f) edgeAmt = 0.0f;
    if (edgeAmt > 0.08f) edgeAmt = 0.08f;
    if (look > 0) {
        float thick = shadeThick;
        if (thick < 0.0f) thick = 0.0f;
        if (thick > 4.0f) thick = 4.0f;
        if (thick < 0.25f) thick = 0.25f;
        InkStep steps[24];
        int n = TitleLookSteps(look, shade, fill, edge, steps, 24);
        for (int i = 0; i < n; i++) {
            const InkStep& s = steps[i];
            TitleBlit(canvas, cw, ch, face, size, x + s.ox * size * thick, y + s.oy * size * thick, text, track,
                      s.grow * size * thick, UnitByte(s.r), UnitByte(s.g), UnitByte(s.b), s.a * fade, pivotX, pivotY, rad);
        }
        if (look == 8) TitleFlareCpu(canvas, cw, ch, face, size, x, y, text, track, fade);
        return;
    }
    TitleShell sh = TitleShellOf(size, edgeAmt, shadeThick);
    if (shade > 0.02f) {
        TitleBlit(canvas, cw, ch, face, size, x, y + sh.shadeY, text, track, sh.shadeGrow, 0, 0, 0, shade * 0.22f * fade, pivotX, pivotY, rad);
        TitleBlit(canvas, cw, ch, face, size, x + size * 0.004f, y + sh.shadeY2, text, track, sh.shadeGrow2, 0, 0, 0, shade * 0.40f * fade, pivotX, pivotY, rad);
    }
    if (sh.edgeOuter > 0.2f && edge) {
        unsigned char er = UnitByte(edge[0]), eg = UnitByte(edge[1]), eb = UnitByte(edge[2]);
        TitleBlit(canvas, cw, ch, face, size, x, y, text, track, sh.edgeOuter, er, eg, eb, 0.40f * fade, pivotX, pivotY, rad);
        TitleBlit(canvas, cw, ch, face, size, x, y, text, track, sh.edgeInner, er, eg, eb, 0.95f * fade, pivotX, pivotY, rad);
    }
    unsigned char fr = UnitByte(fill ? fill[0] : 1.0f);
    unsigned char fg = UnitByte(fill ? fill[1] : 1.0f);
    unsigned char fb = UnitByte(fill ? fill[2] : 1.0f);
    TitleBlit(canvas, cw, ch, face, size, x, y, text, track, 0.0f, fr, fg, fb, fade, pivotX, pivotY, rad);
}

static void TitleMarksCpu(uint8_t* canvas, int cw, int ch, float x0, float y0, float x1, float y1,
                          float weight, int rule, int frame, int motif, const float col[3], const float edgeCol[3], float fade = 1.0f,
                          float pivotX = 0.0f, float pivotY = 0.0f, float rad = 0.0f) {
    if (!canvas || (!rule && !frame && !motif) || !col) return;
    if (fade < 0.0f) fade = 0.0f;
    if (fade > 1.0f) fade = 1.0f;
    if (fade < 0.004f) return;
    unsigned char fr = UnitByte(col[0]);
    unsigned char fg = UnitByte(col[1]);
    unsigned char fb = UnitByte(col[2]);
    unsigned char er = UnitByte(edgeCol ? edgeCol[0] : col[0]);
    unsigned char eg = UnitByte(edgeCol ? edgeCol[1] : col[1]);
    unsigned char eb = UnitByte(edgeCol ? edgeCol[2] : col[2]);
    float t = weight < 1.0f ? 1.0f : weight;
    bool turn = std::fabs(rad) > 0.0008f;
    float cs = turn ? std::cos(rad) : 1.0f;
    float sn = turn ? std::sin(rad) : 0.0f;
    auto solid = [&](float ax, float ay, float bx, float by, unsigned char r, unsigned char gv, unsigned char b, float a) {
        a *= fade;
        if (ax > bx) { float s = ax; ax = bx; bx = s; }
        if (ay > by) { float s = ay; ay = by; by = s; }
        if (!turn) {
            int ix0 = (int)std::floor(ax);
            int iy0 = (int)std::floor(ay);
            int ix1 = (int)std::ceil(bx);
            int iy1 = (int)std::ceil(by);
            if (ix1 <= ix0) ix1 = ix0 + 1;
            if (iy1 <= iy0) iy1 = iy0 + 1;
            for (int yy = iy0; yy < iy1; yy++) {
                if (yy < 0 || yy >= ch) continue;
                for (int xx = ix0; xx < ix1; xx++) {
                    if (xx < 0 || xx >= cw) continue;
                    BlendPixel(canvas + ((size_t)yy * (size_t)cw + (size_t)xx) * 4, r, gv, b, a);
                }
            }
            return;
        }
        int ix0, iy0, ix1, iy1;
        TurnedBounds(ax, ay, bx, by, pivotX, pivotY, cs, sn, ix0, iy0, ix1, iy1);
        ix0 -= 2; iy0 -= 2; ix1 += 2; iy1 += 2;
        for (int yy = iy0; yy < iy1; yy++) {
            if (yy < 0 || yy >= ch) continue;
            for (int xx = ix0; xx < ix1; xx++) {
                if (xx < 0 || xx >= cw) continue;
                float px = (float)xx + 0.5f;
                float py = (float)yy + 0.5f;
                float dx = (px - pivotX) * cs + (py - pivotY) * sn;
                float dy = -(px - pivotX) * sn + (py - pivotY) * cs;
                float lx = pivotX + dx;
                float ly = pivotY + dy;
                float inset = std::min(std::min(lx - ax, bx - lx), std::min(ly - ay, by - ly));
                float cov = SoftCover(inset, 1.2f);
                if (cov <= 0.004f) continue;
                BlendPixel(canvas + ((size_t)yy * (size_t)cw + (size_t)xx) * 4, r, gv, b, a * cov);
            }
        }
    };
    auto diamond = [&](float cx, float cy, float s, unsigned char r, unsigned char gv, unsigned char b, float a) {
        a *= fade;
        if (s < 0.5f) return;
        if (!turn) {
            int ix0 = (int)std::floor(cx - s);
            int iy0 = (int)std::floor(cy - s);
            int ix1 = (int)std::ceil(cx + s);
            int iy1 = (int)std::ceil(cy + s);
            for (int yy = iy0; yy <= iy1; yy++) {
                if (yy < 0 || yy >= ch) continue;
                for (int xx = ix0; xx <= ix1; xx++) {
                    if (xx < 0 || xx >= cw) continue;
                    float dx = std::fabs((float)xx + 0.5f - cx) / s;
                    float dy = std::fabs((float)yy + 0.5f - cy) / s;
                    if (dx + dy <= 1.0f)
                        BlendPixel(canvas + ((size_t)yy * (size_t)cw + (size_t)xx) * 4, r, gv, b, a);
                }
            }
            return;
        }
        int ix0, iy0, ix1, iy1;
        TurnedBounds(cx - s, cy - s, cx + s, cy + s, pivotX, pivotY, cs, sn, ix0, iy0, ix1, iy1);
        ix0 -= 2; iy0 -= 2; ix1 += 2; iy1 += 2;
        for (int yy = iy0; yy <= iy1; yy++) {
            if (yy < 0 || yy >= ch) continue;
            for (int xx = ix0; xx <= ix1; xx++) {
                if (xx < 0 || xx >= cw) continue;
                float px = (float)xx + 0.5f;
                float py = (float)yy + 0.5f;
                float dx = (px - pivotX) * cs + (py - pivotY) * sn;
                float dy = -(px - pivotX) * sn + (py - pivotY) * cs;
                float lx = pivotX + dx;
                float ly = pivotY + dy;
                float ux = std::fabs(lx - cx) / s;
                float uy = std::fabs(ly - cy) / s;
                float inset = (1.0f - ux - uy) * s;
                float cov = SoftCover(inset, 1.2f);
                if (cov <= 0.004f) continue;
                BlendPixel(canvas + ((size_t)yy * (size_t)cw + (size_t)xx) * 4, r, gv, b, a * cov);
            }
        }
    };
    float cx = (x0 + x1) * 0.5f;
    float mid = (y0 + y1) * 0.5f;
    if (motif == 5 || motif == 10) {
        float pad = motif == 5 ? t * 1.4f : 0.0f;
        solid(x0 - pad, y0 - pad * 0.35f, x1 + pad, y1 + pad * 0.35f, er, eg, eb, motif == 5 ? 0.55f : 0.38f);
        if (motif == 10) {
            solid(x0, y0, x1, y0 + t, fr, fg, fb, 0.95f);
            solid(x0, y1 - t, x1, y1, fr, fg, fb, 0.95f);
            solid(x0, y0, x0 + t, y1, fr, fg, fb, 0.95f);
            solid(x1 - t, y0, x1, y1, fr, fg, fb, 0.95f);
        }
    }
    if (rule == 1 || rule == 3) solid(x0, y1, x1, y1 + t, fr, fg, fb, 0.92f);
    if (rule == 2 || rule == 3) solid(x0, y0 - t, x1, y0, fr, fg, fb, 0.92f);
    float arm = (x1 - x0) * 0.18f;
    if (arm < t * 3.0f) arm = t * 3.0f;
    if (frame == 1) {
        solid(x0, y0, x0 + arm, y0 + t, fr, fg, fb, 0.92f);
        solid(x0, y0, x0 + t, y0 + arm, fr, fg, fb, 0.92f);
        solid(x1 - arm, y0, x1, y0 + t, fr, fg, fb, 0.92f);
        solid(x1 - t, y0, x1, y0 + arm, fr, fg, fb, 0.92f);
        solid(x0, y1 - t, x0 + arm, y1, fr, fg, fb, 0.92f);
        solid(x0, y1 - arm, x0 + t, y1, fr, fg, fb, 0.92f);
        solid(x1 - arm, y1 - t, x1, y1, fr, fg, fb, 0.92f);
        solid(x1 - t, y1 - arm, x1, y1, fr, fg, fb, 0.92f);
    } else if (frame == 2) {
        solid(x0, y0, x1, y0 + t, fr, fg, fb, 0.92f);
        solid(x0, y1 - t, x1, y1, fr, fg, fb, 0.92f);
        solid(x0, y0, x0 + t, y1, fr, fg, fb, 0.92f);
        solid(x1 - t, y0, x1, y1, fr, fg, fb, 0.92f);
    } else if (frame == 3) {
        float h = (y1 - y0) * 0.35f;
        solid(x0, mid - h, x0 + t, mid + h, fr, fg, fb, 0.92f);
        solid(x1 - t, mid - h, x1, mid + h, fr, fg, fb, 0.92f);
    }
    if (motif == 1) {
        float cap = t * 4.0f;
        solid(x0 - t * 2.0f, y0, x0 - t, y1, fr, fg, fb, 0.95f);
        solid(x0 - t * 2.0f, y0, x0 + cap, y0 + t, fr, fg, fb, 0.95f);
        solid(x0 - t * 2.0f, y1 - t, x0 + cap, y1, fr, fg, fb, 0.95f);
        solid(x1 + t, y0, x1 + t * 2.0f, y1, fr, fg, fb, 0.95f);
        solid(x1 - cap, y0, x1 + t * 2.0f, y0 + t, fr, fg, fb, 0.95f);
        solid(x1 - cap, y1 - t, x1 + t * 2.0f, y1, fr, fg, fb, 0.95f);
    } else if (motif == 2) {
        diamond(cx, y1 + t * 3.6f, t * 2.6f, fr, fg, fb, 0.95f);
    } else if (motif == 3) {
        float inset = (x1 - x0) * 0.08f;
        solid(x0, y1 + t * 0.5f, x1, y1 + t * 1.15f, fr, fg, fb, 0.95f);
        solid(x0 + inset, y1 + t * 2.1f, x1 - inset, y1 + t * 2.7f, fr, fg, fb, 0.95f);
    } else if (motif == 4) {
        for (int i = 1; i <= 3; i++) {
            float o = t * (2.2f + (float)i * 3.1f);
            float s = t * 0.9f;
            solid(x0 - o - s, mid - s, x0 - o + s, mid + s, fr, fg, fb, 0.95f);
            solid(x1 + o - s, mid - s, x1 + o + s, mid + s, fr, fg, fb, 0.95f);
        }
    } else if (motif == 6) {
        for (int i = 0; i < 5; i++) {
            float ox = x0 - t * 7.0f + (float)i * t * 0.9f;
            float oy = y1 - t * 1.2f - (float)i * t * 0.85f;
            solid(ox, oy, ox + t * 1.15f, oy + t * 2.6f, fr, fg, fb, 0.92f);
        }
    } else if (motif == 7) {
        solid(x0 - t * 0.2f, y0, x0 + t * 2.4f, y1, er, eg, eb, 0.95f);
    } else if (motif == 8) {
        auto chev = [&](float ox) {
            solid(ox, mid - t * 3.2f, ox + t, mid, fr, fg, fb, 0.95f);
            solid(ox + t * 0.8f, mid - t * 0.5f, ox + t * 1.8f, mid + t * 3.2f, fr, fg, fb, 0.95f);
        };
        chev(x0 - t * 7.0f);
        chev(x0 - t * 3.6f);
    } else if (motif == 9) {
        float dash = t * 3.0f;
        float step = dash + t * 1.8f;
        if (step < 1.0f) step = 1.0f;
        for (float x = x0; x < x1; x += step) {
            float x2 = x + dash < x1 ? x + dash : x1;
            solid(x, y1, x2, y1 + t, fr, fg, fb, 0.95f);
        }
    } else if (motif == 11) {
        for (int i = -3; i <= 3; i++) {
            if (i == 0) continue;
            float ox = cx + (float)i * t * 3.6f;
            float h = (i % 2 == 0) ? t * 5.0f : t * 3.0f;
            solid(ox - t * 0.4f, y0 - h, ox + t * 0.4f, y0 - t * 0.8f, fr, fg, fb, 0.9f);
        }
    } else if (motif == 12) {
        solid(x0, y1 + t * 0.3f, x1, y1 + t * 1.05f, fr, fg, fb, 0.95f);
        solid(x0, y1 - t * 0.2f, x0 + t, y1 + t * 1.8f, fr, fg, fb, 0.95f);
        solid(x1 - t, y1 - t * 0.2f, x1, y1 + t * 1.8f, fr, fg, fb, 0.95f);
    } else if (motif == 13) {
        float s = t * 2.4f;
        solid(x0 - s * 2.4f, mid - s, x0 - s * 0.4f, mid + s, er, eg, eb, 0.95f);
    } else if (motif == 14) {
        float s = t * 1.1f;
        auto d = [&](float px, float py) { solid(px - s, py - s, px + s, py + s, fr, fg, fb, 0.95f); };
        d(x0, y0); d(x1, y0); d(x0, y1); d(x1, y1);
    } else if (motif == 15) {
        float len = t * 5.5f;
        solid(x0 - len, y0 - t * 0.45f, x0 - t * 0.6f, y0 + t * 0.45f, fr, fg, fb, 0.95f);
        solid(x0 - t * 0.45f, y0 - len, x0 + t * 0.45f, y0 - t * 0.6f, fr, fg, fb, 0.95f);
        solid(x1 + t * 0.6f, y0 - t * 0.45f, x1 + len, y0 + t * 0.45f, fr, fg, fb, 0.95f);
        solid(x1 - t * 0.45f, y0 - len, x1 + t * 0.45f, y0 - t * 0.6f, fr, fg, fb, 0.95f);
        solid(x0 - len, y1 - t * 0.45f, x0 - t * 0.6f, y1 + t * 0.45f, fr, fg, fb, 0.95f);
        solid(x0 - t * 0.45f, y1 + t * 0.6f, x0 + t * 0.45f, y1 + len, fr, fg, fb, 0.95f);
        solid(x1 + t * 0.6f, y1 - t * 0.45f, x1 + len, y1 + t * 0.45f, fr, fg, fb, 0.95f);
        solid(x1 - t * 0.45f, y1 + t * 0.6f, x1 + t * 0.45f, y1 + len, fr, fg, fb, 0.95f);
    }
}

static void BurnTitles(uint8_t* canvas, int cw, int ch, float t) {
    if (!canvas || cw < 8 || ch < 8 || fontAtlas.empty()) return;
    for (int i = 0; i < (int)titles.size(); i++) {
        const TitleCard& card = titles[i];
        if (card.text.empty() && card.sub.empty()) continue;
        if (t < card.start || t >= card.start + card.duration) continue;
        TitlePlace place = TitlePlaceOf(card.kind, (float)ch);
        float sc = card.typeScale;
        if (sc < 0.25f) sc = 0.25f;
        if (sc > 3.0f) sc = 3.0f;
        place.size *= sc;
        place.subSize *= sc;
        Motion mv = TitleMotion(card, t);
        if (mv.alpha <= 0.004f) continue;
        place.size *= mv.scale;
        place.subSize *= mv.scale;
        std::string main = HasHebrew(card.text) ? ReverseUtf8(card.text) : card.text;
        std::string under = HasHebrew(card.sub) ? ReverseUtf8(card.sub) : card.sub;
        int subFace = (card.scriptLine && titleScript) ? 2 : card.face;
        if (place.look == 3) subFace = 5;
        else if (place.look == 6 || place.look == 7) subFace = 3;
        float subSize = place.subSize * (subFace == 2 ? 1.22f : 1.0f);
        float lineH = place.size * 1.12f;
        float subH = subSize * (subFace == 2 ? 1.28f : 1.12f);
        float block = 0;
        if (!main.empty()) block += lineH;
        if (!under.empty()) block += subH;
        if (block < 1.0f) continue;
        float ax = (card.x + mv.ox * 0.5f) * (float)cw;
        float ay = (card.y + mv.oy * 0.5f) * (float)ch;
        float lay = card.rot;
        if (lay < -180.0f) lay = -180.0f;
        if (lay > 180.0f) lay = 180.0f;
        float layRad = lay * 0.01745329252f;
        float rad = (mv.rot + lay) * 0.01745329252f;
        float y = ay - block * 0.5f;
        float mainW = main.empty() ? 0.0f : TitleWidth(card.face, place.size, main, place.track);
        float subW = under.empty() ? 0.0f : TitleWidth(subFace, subSize, under, 0.0f);
        float widest = std::max(mainW, subW);
        float left = place.align == 1 ? ax : ax - widest * 0.5f;
        if (place.bar) {
            int x0 = (int)(left - place.size * 0.45f);
            int x1 = (int)(left + widest + place.size * 0.45f);
            if (place.align == 0) {
                x0 = (int)(ax - widest * 0.5f - place.size * 0.55f);
                x1 = (int)(ax + widest * 0.5f + place.size * 0.55f);
            }
            FillBar(canvas, cw, ch, x0, (int)(y - place.size * 0.2f), x1, (int)(y + block + place.size * 0.15f), 0.72f * mv.alpha, ax, ay, layRad);
        }
        float markX0 = left - place.size * 0.28f;
        float markX1 = left + widest + place.size * 0.28f;
        if (place.align == 0) {
            markX0 = ax - widest * 0.5f - place.size * 0.42f;
            markX1 = ax + widest * 0.5f + place.size * 0.42f;
        }
        float markY0 = y - place.size * 0.08f;
        float markY1 = y + block - place.size * 0.02f;
        if (place.rule || place.frame || place.motif)
            TitleMarksCpu(canvas, cw, ch, markX0, markY0, markX1, markY1, place.size * 0.035f, place.rule, place.frame, place.motif, card.fill, card.edge, mv.alpha, ax, ay, layRad);
        auto one = [&](const std::string& s, int face, float sz, float yy, float track, bool second) {
            if (s.empty()) return;
            float w = TitleWidth(face, sz, s, track);
            float x = place.align == 1 ? left : ax - w * 0.5f;
            float inkFill[3] = {card.fill[0], card.fill[1], card.fill[2]};
            if (place.look == 4 && second) { inkFill[0] = 0.91f; inkFill[1] = 0.34f; inkFill[2] = 0.28f; }
            LetterAnim la;
            const LetterAnim* prevL = gLetters;
            if (card.anim >= 19) {
                la.kind = card.anim;
                la.local = t - card.start;
                la.dur = card.duration;
                la.speed = card.animSpeed;
                la.fadeOut = card.animOut;
                la.zoom = card.animZoom;
                la.spin = card.animSpin;
                la.lineW = w;
                gLetters = &la;
            }
            if (place.ghost)
                TitlePaintCpu(canvas, cw, ch, face, sz, x - sz * 0.045f, yy, s, track, card.edge, card.edge, 0.0f, 0.0f, mv.alpha, ax, ay, rad);
            TitlePaintCpu(canvas, cw, ch, face, sz, x, yy, s, track, inkFill, card.edge, card.edgeAmt, card.shade, mv.alpha, ax, ay, rad, card.shadeThick, place.look);
            gLetters = prevL;
        };
        if (place.subAbove) {
            one(under, subFace, subSize, y, 0.0f, true);
            if (!under.empty()) y += subH;
            one(main, card.face, place.size, y, place.track, false);
        } else {
            one(main, card.face, place.size, y, place.track, false);
            if (!main.empty()) y += lineH;
            one(under, subFace, subSize, y, 0.0f, true);
        }
    }
}

#ifdef _MSC_VER
#pragma optimize("", off)
#endif
void ExportSession::StepMp3() {
    if (!active) return;
    if (audioWritten >= audioTotal) {
        Finish(true);
        return;
    }
    int chunk = aFrameSize > 0 ? aFrameSize : 1152;
    int64_t left = audioTotal - audioWritten;
    int n = left < chunk ? (int)left : chunk;
    if (n < 1) {
        Finish(true);
        return;
    }
    double t = (double)audioWritten / 48000.0;
    std::vector<int16_t> tmp((size_t)n * 2);
    MixTimeline(t, n, tmp.data());
    afifo.insert(afifo.end(), tmp.begin(), tmp.end());
    audioWritten += n;
    if (!DrainAudio(false)) {
        Fail("Audio encode failed");
        return;
    }
    frameIndex = (int)(audioWritten / chunk);
    if (frameIndex > total) frameIndex = total;
    int pct = total ? (frameIndex * 100) / total : 0;
    if (pct > 100) pct = 100;
    char buf[128];
    snprintf(buf, sizeof(buf), "Audio MP3 %d%%", pct);
    status = buf;
    previewStatus = status;
}

void ExportSession::Step() {
    if (!active) return;
    if (audioOnly) { StepMp3(); return; }
    if (phase == 1) { StepRife(); return; }
    if (frameIndex >= total) {
        if (rifeOn && outFps > baseFps) { BeginRifePass(); return; }
        Finish(true);
        return;
    }
    double t = (double)frameIndex / (double)fps;
    std::fill(canvas.begin(), canvas.end(), 0);
    int top = -1, bestTrack = 99;
    for (int i = 0; i < (int)clips.size(); i++) {
        if (clips[i].track >= 3) continue;
        if (t < clips[i].startTime || t >= clips[i].startTime + clips[i].duration) continue;
        if (clips[i].track <= bestTrack) { bestTrack = clips[i].track; top = i; }
    }
    int plate = -1;
    if (top >= 0 && clips[top].mediaId >= 0 && clips[top].mediaId < (int)media.size()
        && SolidHasAlpha(media[clips[top].mediaId].path)) {
        plate = top;
        top = ClipBelow(plate, (float)t);
    }
    if (top >= 0) {
        int ta = -1, tb = -1;
        float tp = 0;
        std::string tid;
        bool useFx = TransitionForClip(top, (float)t, ta, tb, tp, tid);
        if (useFx) {
            double nextT = (double)(frameIndex + 1) / (double)fps;
            int na = -1, nb2 = -1;
            float np = 0;
            std::string nid;
            if (!TransitionForClip(top, (float)nextT, na, nb2, np, nid)) {
                auto alive = [&](int c) {
                    if (c < 0 || c >= (int)clips.size()) return false;
                    float end = clips[c].startTime + clips[c].duration;
                    return nextT >= (double)clips[c].startTime && nextT < (double)end;
                };
                bool aLive = alive(ta);
                bool bLive = alive(tb);
                if (bLive && !aLive) tp = 1.0f;
                else if (aLive && !bLive) tp = 0.0f;
                else if (bLive && aLive) tp = 1.0f;
            }
        }
        auto blitClip = [&](int ci, double when) {
            if (ci < 0 || ci >= (int)clips.size()) return false;
            const Clip& c = clips[ci];
            double local = ClipLocalTime(ci, (float)when);
            float speed = RampSpeedAt(c, (float)local);
            double mediaT = ClipMediaAt(c, (float)local);
            float cover = OpacityAt(c, (float)local);
            std::vector<uint8_t> mid;
            int mw = 0, mh = 0;
            if (RifePair(c.mediaId, mediaT, speed, mid, mw, mh)) {
                int idx = OpenDec(c.mediaId);
                if (idx < 0 || idx >= (int)decs.size()) return false;
                ExpDec& d = decs[idx];
                std::vector<uint8_t> saved = std::move(d.rgba);
                int srw = d.rw, srh = d.rh;
                d.rgba = std::move(mid);
                d.rw = mw;
                d.rh = mh;
                if (!c.picFx.empty()) {
                    std::vector<OverlayFx> timed;
                    timed.reserve(c.picFx.size());
                    for (OverlayFx o : c.picFx) {
                        o.start = c.startTime;
                        o.duration = std::max(0.05f, c.duration);
                        timed.push_back(std::move(o));
                    }
                    OverlayStampList(d.rgba.data(), d.rw, d.rh, (float)when, timed);
                }
                BlitToCanvas(idx, &c, cover, (float)local);
                d.rgba = std::move(saved);
                d.rw = srw;
                d.rh = srh;
                return true;
            }
            int idx = OpenDec(c.mediaId);
            if (!EnsureFrame(c.mediaId, mediaT)) return false;
            std::vector<uint8_t> fxBack;
            if (!c.picFx.empty() && idx >= 0 && idx < (int)decs.size() && !decs[idx].rgba.empty()) {
                fxBack = decs[idx].rgba;
                std::vector<OverlayFx> timed;
                timed.reserve(c.picFx.size());
                for (OverlayFx o : c.picFx) {
                    o.start = c.startTime;
                    o.duration = std::max(0.05f, c.duration);
                    timed.push_back(std::move(o));
                }
                OverlayStampList(decs[idx].rgba.data(), decs[idx].rw, decs[idx].rh, (float)when, timed);
            }
            BlitToCanvas(idx, &c, cover, (float)local);
            if (!fxBack.empty() && idx >= 0 && idx < (int)decs.size()) decs[idx].rgba.swap(fxBack);
            return true;
        };
        int bg[2] = {-1, -1};
        int nb = 0;
        int partner = useFx ? ta : -1;
        int drive = useFx ? tb : top;
        bool gaps = FrontLeavesGaps(top, partner, plate, drive, (float)t, bg, nb);
        bool bgFx = false;
        int ba = -1, bb = -1;
        float bp = 0;
        std::string bid;
        if (gaps && !useFx && nb == 2 && TransitionForClip(bg[1], (float)t, ba, bb, bp, bid)) {
            if ((ba == bg[0] && bb == bg[1]) || (ba == bg[1] && bb == bg[0])) bgFx = true;
        }
        if (bgFx) {
            static std::vector<uint8_t> frameA, frameB;
            std::fill(canvas.begin(), canvas.end(), 0);
            if (blitClip(ba, t)) frameA = canvas;
            else frameA.assign(canvas.size(), 0);
            std::fill(canvas.begin(), canvas.end(), 0);
            if (blitClip(bb, t)) frameB = canvas;
            else frameB.assign(canvas.size(), 0);
            FxComposite(bid.c_str(), bp, canvas.data(), w, h,
                        frameA.data(), w, h, frameB.data(), w, h);
        } else if (gaps) {
            for (int i = 0; i < nb; i++) blitClip(bg[i], t);
        }
        if (useFx) {
            static std::vector<uint8_t> frameA, frameB, bgKeep;
            if (gaps) bgKeep = canvas;
            std::fill(canvas.begin(), canvas.end(), 0);
            if (blitClip(ta, t)) frameA = canvas;
            else frameA.assign(canvas.size(), 0);
            std::fill(canvas.begin(), canvas.end(), 0);
            if (blitClip(tb, t)) frameB = canvas;
            else frameB.assign(canvas.size(), 0);
            FxLook early;
            FxEvaluate(tid.c_str(), tp, early);
            if (!gaps || early.shape != 0) {
                FxComposite(tid.c_str(), tp, canvas.data(), w, h,
                            frameA.data(), w, h, frameB.data(), w, h);
            } else {
                FxLook look;
                FxEvaluate(tid.c_str(), tp, look);
                float wb0 = look.alphaB;
                if (wb0 < 0) wb0 = 0;
                if (wb0 > 1) wb0 = 1;
                float wa0 = 1.0f - wb0;
                canvas = bgKeep;
                auto sample = [&](const std::vector<uint8_t>& img, int x, int y, float scale, int& r, int& g, int& b, int& a) {
                    r = g = b = a = 0;
                    if ((int)img.size() < w * h * 4 || scale < 0.05f) return;
                    if (std::fabs(scale - 1.0f) <= 0.0008f) {
                        const uint8_t* p = img.data() + ((size_t)y * (size_t)w + (size_t)x) * 4;
                        r = p[0]; g = p[1]; b = p[2]; a = p[3];
                        return;
                    }
                    float u = ((x + 0.5f) / (float)w - 0.5f) / scale + 0.5f;
                    float v = ((y + 0.5f) / (float)h - 0.5f) / scale + 0.5f;
                    if (u < 0.0f || v < 0.0f || u >= 1.0f || v >= 1.0f) return;
                    int ix = (int)(u * (float)w);
                    int iy = (int)(v * (float)h);
                    if (ix < 0) ix = 0;
                    if (iy < 0) iy = 0;
                    if (ix >= w) ix = w - 1;
                    if (iy >= h) iy = h - 1;
                    const uint8_t* p = img.data() + ((size_t)iy * (size_t)w + ix) * 4;
                    r = p[0]; g = p[1]; b = p[2]; a = p[3];
                };
                for (int y = 0; y < h; y++) {
                    for (int x = 0; x < w; x++) {
                        int ar, ag, ab, aa, br, bgg, bb, ba;
                        sample(frameA, x, y, look.scaleA, ar, ag, ab, aa);
                        sample(frameB, x, y, look.scaleB, br, bgg, bb, ba);
                        float u = ((float)x + 0.5f) / (float)w;
                        float v = ((float)y + 0.5f) / (float)h;
                        float wa = aa ? wa0 : 0.0f;
                        float wb = ba ? wb0 : 0.0f;
                        if (look.wipe == 1) { bool takeB = u < wb0; wa = (takeB || !aa) ? 0.0f : 1.0f; wb = (takeB && ba) ? 1.0f : 0.0f; }
                        else if (look.wipe == 2) { bool takeB = u > 1.0f - wb0; wa = (takeB || !aa) ? 0.0f : 1.0f; wb = (takeB && ba) ? 1.0f : 0.0f; }
                        else if (look.wipe == 3) { bool takeB = v < wb0; wa = (takeB || !aa) ? 0.0f : 1.0f; wb = (takeB && ba) ? 1.0f : 0.0f; }
                        else if (look.wipe == 4) { bool takeB = v > 1.0f - wb0; wa = (takeB || !aa) ? 0.0f : 1.0f; wb = (takeB && ba) ? 1.0f : 0.0f; }
                        float sum = wa + wb;
                        size_t i = ((size_t)y * (size_t)w + x) * 4;
                        const uint8_t* s = canvas.data() + i;
                        float rr, rg, rbv;
                        if (sum <= 0.001f) {
                            rr = s[0];
                            rg = s[1];
                            rbv = s[2];
                        } else {
                            float keep = 1.0f - sum;
                            if (keep < 0) keep = 0;
                            rr = ar * wa + br * wb + s[0] * keep;
                            rg = ag * wa + bgg * wb + s[1] * keep;
                            rbv = ab * wa + bb * wb + s[2] * keep;
                        }
                        if (look.dip > 0.001f) {
                            float k = look.dip > 1.0f ? 1.0f : look.dip;
                            rr = rr * (1.0f - k) + look.dipR * 255.0f * k;
                            rg = rg * (1.0f - k) + look.dipG * 255.0f * k;
                            rbv = rbv * (1.0f - k) + look.dipB * 255.0f * k;
                        }
                        canvas[i] = (uint8_t)std::min(255, (int)rr);
                        canvas[i + 1] = (uint8_t)std::min(255, (int)rg);
                        canvas[i + 2] = (uint8_t)std::min(255, (int)rbv);
                        canvas[i + 3] = 255;
                    }
                }
            }
        } else {
            blitClip(top, t);
        }
        if (top >= 0 && top < (int)clips.size()) {
            BusSegment cg = ClipGradeOf(clips[top]);
            if (BusActive(cg)) GradeCanvas(canvas.data(), w, h, cg, frameIndex);
        }
    }
    if (plate >= 0) {
        const Clip& c = clips[plate];
        int idx = OpenDec(c.mediaId);
        if (EnsureFrame(c.mediaId, 0)) BlitToCanvas(idx, &c, OpacityAt(c, (float)t - c.startTime), (float)t - c.startTime);
    }
    int gsList[6];
    int gsN = 0;
    for (int s = gExtraGs - 1; s >= 0; s--) gsList[gsN++] = FindGsOnTrack(kExtraGs0 + s, (float)t);
    gsList[gsN++] = FindGsClip((float)t);
    for (int gi = 0; gi < gsN; gi++) {
    int gs = gsList[gi];
    if (gs >= 0) {
        const Clip& c = clips[gs];
        float speed = RampSpeedAt(c, ClipLocalTime(gs, (float)t));
        double mediaT = ClipMediaAt(c, ClipLocalTime(gs, (float)t));
        std::vector<uint8_t> base = canvas;
        std::vector<uint8_t> mid;
        int mw = 0, mh = 0;
        float gsCover = c.gsOpacity * OpacityAt(c, (float)t - c.startTime);
        float gsX = c.gsX, gsY = c.gsY, gsSc = c.gsScale, gsAsp = c.gsAspect, gsRot = c.gsRot;
        PoseClip(c, (float)t, gsX, gsY, gsSc, gsAsp, gsRot, gsCover);
        if (RifePair(c.mediaId, mediaT, speed, mid, mw, mh)) {
            BlendChromaPlaced(base.data(), w, h, mid.data(), mw, mh,
                              c.keySim, c.keySoft, c.keySpill, gsX, gsY, gsSc, gsCover, gsAsp, gsRot, c.gsShade, c.gsShadeSize);
            canvas.swap(base);
        } else {
            int idx = OpenDec(c.mediaId);
            if (idx >= 0 && EnsureFrame(c.mediaId, mediaT) && idx < (int)decs.size() && !decs[idx].rgba.empty()) {
                ExpDec& d = decs[idx];
                BlendChromaPlaced(base.data(), w, h, d.rgba.data(), d.rw, d.rh,
                                  c.keySim, c.keySoft, c.keySpill, gsX, gsY, gsSc, gsCover, gsAsp, gsRot, c.gsShade, c.gsShadeSize);
                canvas.swap(base);
            }
        }
    }
    }
    bool limitFx = false;
    std::vector<uint8_t> fxBefore;
    if (top >= 0 && top < (int)clips.size() && (ClipLeavesGap(top, 1.0f) || !clips[top].masks.empty())) {
        for (const OverlayFx& o : gOverlays) {
            if ((float)t >= o.start && (float)t < o.start + o.duration) { limitFx = true; break; }
        }
    }
    if (limitFx) fxBefore = canvas;
    OverlayStamp(canvas.data(), w, h, (float)t);
    if (limitFx && fxBefore.size() == canvas.size()) {
        Clip posed = clips[top];
        float cover = 1.0f;
        PoseClip(posed, (float)t, posed.gsX, posed.gsY, posed.gsScale, posed.gsAspect, posed.gsRot, cover);
        float picAspect = 16.0f / 9.0f;
        if (posed.mediaId >= 0 && posed.mediaId < (int)media.size() && media[posed.mediaId].aspect > 0.05f)
            picAspect = media[posed.mediaId].aspect;
        float frameW = (float)w, frameH = (float)h;
        float areaAspect = frameW / std::max(1.0f, frameH);
        float boxW = frameW, boxH = frameH, boxX = 0.0f, boxY = 0.0f;
        if (picAspect > areaAspect) { boxH = frameW / picAspect; boxY = (frameH - boxH) * 0.5f; }
        else { boxW = frameH * picAspect; boxX = (frameW - boxW) * 0.5f; }
        float aspect = posed.gsAspect < 0.05f ? 1.0f : posed.gsAspect;
        float cx = boxX + boxW * 0.5f + posed.gsX * boxW * 0.5f;
        float cy = boxY + boxH * 0.5f + posed.gsY * boxH * 0.5f;
        float hw = boxW * 0.5f * posed.gsScale * aspect;
        float hh = boxH * 0.5f * posed.gsScale;
        float rad = posed.gsRot * 0.01745329252f;
        float cs = std::cos(rad), sn = std::sin(rad);
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                float dx = (x + 0.5f) - cx;
                float dy = (y + 0.5f) - cy;
                float lx = dx * cs + dy * sn;
                float ly = -dx * sn + dy * cs;
                bool inside = std::fabs(lx) <= hw && std::fabs(ly) <= hh;
                float keep = inside ? 1.0f : 0.0f;
                if (inside && !posed.masks.empty() && hw > 0.5f && hh > 0.5f)
                    keep = MaskCoverAt(&posed, lx / (hw * 2.0f) + 0.5f, ly / (hh * 2.0f) + 0.5f);
                if (keep >= 0.999f) continue;
                size_t i = ((size_t)y * (size_t)w + (size_t)x) * 4;
                if (keep <= 0.001f) {
                    canvas[i] = fxBefore[i];
                    canvas[i + 1] = fxBefore[i + 1];
                    canvas[i + 2] = fxBefore[i + 2];
                    canvas[i + 3] = fxBefore[i + 3];
                } else {
                    for (int ch = 0; ch < 4; ch++) {
                        float v = (float)fxBefore[i + ch] * (1.0f - keep) + (float)canvas[i + ch] * keep;
                        canvas[i + ch] = (uint8_t)std::lround(v);
                    }
                }
            }
        }
    }
    if (const BusSegment* bs = BusAt((float)t)) GradeCanvas(canvas.data(), w, h, *bs, frameIndex);
    BurnTitles(canvas.data(), w, h, (float)t);
    if (burnSubs && !rifeOn) BurnSubtitles(canvas.data(), w, h, (float)t);
    if (!vframe || av_frame_make_writable(vframe) < 0) { Fail("Video frame failed"); return; }
    uint8_t* srcData[1] = { canvas.data() };
    int srcLines[1] = { w * 4 };
    sws_scale(toYuv, srcData, srcLines, 0, h, vframe->data, vframe->linesize);
    vframe->pts = frameIndex;
    int send = avcodec_send_frame(vctx, vframe);
    if (send == AVERROR(EAGAIN)) {
        if (!WriteEncoded(vctx, vst)) { Fail("Video write failed"); return; }
        send = avcodec_send_frame(vctx, vframe);
    }
    if (send < 0) { Fail("Video encode failed"); return; }
    if (!WriteEncoded(vctx, vst)) { Fail("Video write failed"); return; }
    if (actx && swr) {
        int64_t want = av_rescale((int64_t)frameIndex + 1, 48000, fps);
        int n = (int)(want - audioWritten);
        if (n > 0) {
            std::vector<int16_t> tmp((size_t)n * 2);
            MixTimeline(t, n, tmp.data());
            afifo.insert(afifo.end(), tmp.begin(), tmp.end());
            audioWritten += n;
        }
        if (!DrainAudio(false)) { Fail("Audio encode failed"); return; }
    }
    frameIndex++;
    int pct = total ? (frameIndex * 100) / total : 0;
    char buf[192];
    if (rifeOn)
        snprintf(buf, sizeof(buf), "Rendering %d%%  (%d/%d)  then RIFE", pct, frameIndex, total);
    else
        snprintf(buf, sizeof(buf), "Export %d%%  (%d/%d)  %dx%d", pct, frameIndex, total, w, h);
    status = buf;
    previewStatus = status;
}

void ExportSession::SealPass() {
    if (actx && swr) DrainAudio(true);
    if (vctx) { avcodec_send_frame(vctx, nullptr); WriteEncoded(vctx, vst); }
    if (actx) { avcodec_send_frame(actx, nullptr); WriteEncoded(actx, ast); }
    if (fmt && headerWritten) av_write_trailer(fmt);
    headerWritten = false;
    for (auto& d : decs) {
        if (d.fit) sws_freeContext(d.fit);
        if (d.sws) sws_freeContext(d.sws);
        if (d.frame) av_frame_free(&d.frame);
        if (d.pkt) av_packet_free(&d.pkt);
        if (d.ctx) avcodec_free_context(&d.ctx);
        if (d.hw) { d.hw->Free(); delete d.hw; d.hw = nullptr; }
        if (d.fmt) avformat_close_input(&d.fmt);
        d.fit = nullptr;
        d.sws = nullptr;
    }
    decs.clear();
    if (swr) swr_free(&swr);
    if (toYuv) { sws_freeContext(toYuv); toYuv = nullptr; }
    if (vframe) av_frame_free(&vframe);
    if (aframe) av_frame_free(&aframe);
    if (pkt) av_packet_free(&pkt);
    if (vctx) avcodec_free_context(&vctx);
    if (actx) avcodec_free_context(&actx);
    if (fmt) {
        if (fmt->pb) avio_closep(&fmt->pb);
        avformat_free_context(fmt);
        fmt = nullptr;
    }
    vst = nullptr;
    ast = nullptr;
    afifo.clear();
}

bool ExportSession::ReadRifeFrame(std::vector<uint8_t>& dst) {
    if (!rifeIn || !rifeDec || !rifePkt || !rifeFrame) return false;
    while (av_read_frame(rifeIn, rifePkt) >= 0) {
        if (rifePkt->stream_index != rifeStream) { av_packet_unref(rifePkt); continue; }
        int send = avcodec_send_packet(rifeDec, rifePkt);
        av_packet_unref(rifePkt);
        if (send < 0 && send != AVERROR(EAGAIN)) continue;
        if (avcodec_receive_frame(rifeDec, rifeFrame) != 0) continue;
        if (rifeFrame->width <= 0 || rifeFrame->height <= 0) continue;
        if (!rifeSws) {
            rifeSws = sws_getContext(rifeFrame->width, rifeFrame->height, (AVPixelFormat)rifeFrame->format,
                                     w, h, AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
            prevRGBA.assign((size_t)w * (size_t)h * 4, 0);
        }
        if (!rifeSws) return false;
        dst.assign((size_t)w * (size_t)h * 4, 0);
        uint8_t* data[1] = { dst.data() };
        int lines[1] = { w * 4 };
        sws_scale(rifeSws, rifeFrame->data, rifeFrame->linesize, 0, rifeFrame->height, data, lines);
        size_t n = (size_t)w * (size_t)h;
        for (size_t i = 0; i < n; i++) dst[i * 4 + 3] = 255;
        return true;
    }
    return false;
}

void ExportSession::ReleasePassDecoder() {
    if (rifeSws) { sws_freeContext(rifeSws); rifeSws = nullptr; }
    if (rifeFrame) av_frame_free(&rifeFrame);
    if (rifePkt) av_packet_free(&rifePkt);
    if (rifeDec) avcodec_free_context(&rifeDec);
    if (rifeIn) avformat_close_input(&rifeIn);
    if (rifeAudio) avformat_close_input(&rifeAudio);
    rifeStream = -1;
}

bool ExportSession::BeginRifePass() {
    std::string rendered = tempPath;
    SealPass();
    std::string err;
    if (!RifeStartup(err)) { Fail(err.c_str()); return false; }
    if (avformat_open_input(&rifeIn, rendered.c_str(), nullptr, nullptr) < 0 || avformat_find_stream_info(rifeIn, nullptr) < 0) {
        Fail("Cannot open the rendered video");
        return false;
    }
    for (unsigned i = 0; i < rifeIn->nb_streams; i++) {
        if (rifeIn->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { rifeStream = (int)i; break; }
    }
    if (rifeStream < 0) { Fail("Rendered video has no picture"); return false; }
    const AVCodec* codec = avcodec_find_decoder(rifeIn->streams[rifeStream]->codecpar->codec_id);
    rifeDec = codec ? avcodec_alloc_context3(codec) : nullptr;
    if (!rifeDec || avcodec_parameters_to_context(rifeDec, rifeIn->streams[rifeStream]->codecpar) < 0 || avcodec_open2(rifeDec, codec, nullptr) < 0) {
        Fail("Cannot decode the rendered video");
        return false;
    }
    rifeFrame = av_frame_alloc();
    rifePkt = av_packet_alloc();
    if (!ReadRifeFrame(prevRGBA)) { Fail("Rendered video is empty"); return false; }
    haveNext = ReadRifeFrame(nextRGBA);
    emitMid = false;
    rifeSlot = 0;

    if (avformat_alloc_output_context2(&fmt, nullptr, "mp4", finalPath.c_str()) < 0 || !fmt) {
        Fail("Cannot create the final mp4");
        return false;
    }
    const AVCodec* vcodec = avcodec_find_encoder_by_name("h264_nvenc");
    bool nv = vcodec != nullptr;
    if (!vcodec) vcodec = avcodec_find_encoder_by_name("libx264");
    if (!vcodec) vcodec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!vcodec) { Fail("Encoder not found"); return false; }
    vctx = avcodec_alloc_context3(vcodec);
    vctx->width = w;
    vctx->height = h;
    vctx->time_base = AVRational{1, outFps};
    vctx->framerate = AVRational{outFps, 1};
    vctx->gop_size = outFps;
    vctx->max_b_frames = 0;
    vctx->pix_fmt = AV_PIX_FMT_YUV420P;
    int64_t br = (int64_t)w * (int64_t)h;
    if (br < 4000000) br = 4000000;
    if (br > 80000000) br = 80000000;
    vctx->bit_rate = br;
    if (fmt->oformat->flags & AVFMT_GLOBALHEADER) vctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
    if (nv && vctx->priv_data) {
        av_opt_set(vctx->priv_data, "preset", "p1", 0);
        av_opt_set(vctx->priv_data, "rc", "vbr", 0);
        av_opt_set(vctx->priv_data, "cq", "19", 0);
    } else if (vctx->priv_data) {
        av_opt_set(vctx->priv_data, "preset", "veryfast", 0);
        av_opt_set(vctx->priv_data, "crf", "20", 0);
    }
    if (avcodec_open2(vctx, vcodec, nullptr) < 0) { Fail("Cannot open the final encoder"); return false; }
    vst = avformat_new_stream(fmt, nullptr);
    if (!vst) { Fail("Cannot add the final video"); return false; }
    avcodec_parameters_from_context(vst->codecpar, vctx);
    vst->time_base = vctx->time_base;

    int astream = -1;
    if (!videoOnly && avformat_open_input(&rifeAudio, rendered.c_str(), nullptr, nullptr) == 0 && avformat_find_stream_info(rifeAudio, nullptr) == 0) {
        for (unsigned i = 0; i < rifeAudio->nb_streams; i++) {
            if (rifeAudio->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) { astream = (int)i; break; }
        }
        if (astream >= 0) {
            ast = avformat_new_stream(fmt, nullptr);
            if (ast) {
                avcodec_parameters_copy(ast->codecpar, rifeAudio->streams[astream]->codecpar);
                ast->codecpar->codec_tag = 0;
                ast->time_base = rifeAudio->streams[astream]->time_base;
            }
        }
    }
    if (avio_open(&fmt->pb, finalPath.c_str(), AVIO_FLAG_WRITE) < 0) { Fail("Cannot open the final file"); return false; }
    AVDictionary* opt = nullptr;
    av_dict_set(&opt, "movflags", "+faststart", 0);
    if (avformat_write_header(fmt, &opt) < 0) { av_dict_free(&opt); Fail("Cannot write the final header"); return false; }
    av_dict_free(&opt);
    headerWritten = true;
    if (rifeAudio && ast && astream >= 0) {
        AVPacket* ap = av_packet_alloc();
        while (ap && av_read_frame(rifeAudio, ap) >= 0) {
            if (ap->stream_index == astream) {
                av_packet_rescale_ts(ap, rifeAudio->streams[astream]->time_base, ast->time_base);
                ap->stream_index = ast->index;
                av_interleaved_write_frame(fmt, ap);
            }
            av_packet_unref(ap);
        }
        av_packet_free(&ap);
        avformat_close_input(&rifeAudio);
    }
    vframe = av_frame_alloc();
    vframe->format = vctx->pix_fmt;
    vframe->width = w;
    vframe->height = h;
    if (av_frame_get_buffer(vframe, 32) < 0) { Fail("Out of memory"); return false; }
    toYuv = sws_getContext(w, h, AV_PIX_FMT_RGBA, w, h, vctx->pix_fmt, SWS_BILINEAR, nullptr, nullptr, nullptr);
    if (!toYuv) { Fail("Scaler failed"); return false; }
    pkt = av_packet_alloc();
    canvas.assign((size_t)w * (size_t)h * 4, 0);
    frameIndex = 0;
    total = (int)std::llround(timelineEnd * (double)outFps);
    if (total < 1) total = 1;
    phase = 1;
    fps = outFps;
    status = RifeProbe().detail;
    previewStatus = status;
    return true;
}

void ExportSession::StepRife() {
    if (frameIndex >= total) { Finish(true); return; }
    double t = (double)frameIndex / (double)std::max(1, outFps);
    const uint8_t* src = prevRGBA.empty() ? nullptr : prevRGBA.data();
    int factor = rifeFactor < 2 ? 2 : rifeFactor;
    if (rifeSlot > 0 && haveNext && !nextRGBA.empty() && nextRGBA.size() == prevRGBA.size()) {
        float ts = (float)rifeSlot / (float)factor;
        rifeMid.assign(prevRGBA.size(), 255);
        if (!RifeRun(prevRGBA.data(), nextRGBA.data(), w, h, ts, rifeMid.data())) rifeMid = prevRGBA;
        src = rifeMid.data();
    }
    if (src && canvas.size() == prevRGBA.size()) memcpy(canvas.data(), src, canvas.size());
    BurnTitles(canvas.data(), w, h, (float)t);
    if (burnSubs) BurnSubtitles(canvas.data(), w, h, (float)t);
    if (!vframe || av_frame_make_writable(vframe) < 0) { Fail("Video frame failed"); return; }
    uint8_t* data[1] = { canvas.data() };
    int lines[1] = { w * 4 };
    sws_scale(toYuv, data, lines, 0, h, vframe->data, vframe->linesize);
    vframe->pts = frameIndex;
    int send = avcodec_send_frame(vctx, vframe);
    if (send == AVERROR(EAGAIN)) {
        if (!WriteEncoded(vctx, vst)) { Fail("Video write failed"); return; }
        send = avcodec_send_frame(vctx, vframe);
    }
    if (send < 0) { Fail("Video encode failed"); return; }
    if (!WriteEncoded(vctx, vst)) { Fail("Video write failed"); return; }
    if (haveNext) {
        rifeSlot++;
        if (rifeSlot >= factor) {
            prevRGBA.swap(nextRGBA);
            haveNext = ReadRifeFrame(nextRGBA);
            rifeSlot = 0;
        }
    }
    frameIndex++;
    int pct = total ? (frameIndex * 100) / total : 0;
    char buf[160];
    if (RifeProbe().cuda)
        snprintf(buf, sizeof(buf), "RIFE GPU %d%%  (%d/%d)", pct, frameIndex, total);
    else
        snprintf(buf, sizeof(buf), "RIFE CPU %d%%  (%d/%d)  %s", pct, frameIndex, total, RifeProbe().detail.c_str());
    status = buf;
    previewStatus = status;
}

void ExportSession::Finish(bool ok) {
    if (actx && swr) DrainAudio(true);
    if (vctx) {
        avcodec_send_frame(vctx, nullptr);
        WriteEncoded(vctx, vst);
    }
    if (actx) {
        avcodec_send_frame(actx, nullptr);
        WriteEncoded(actx, ast);
    }
    if (fmt && headerWritten) av_write_trailer(fmt);
    headerWritten = false;
    std::string saved = finalPath.empty() ? path : finalPath;
    CloseAll();
    if (ok) {
        status = "Exported " + saved;
        previewStatus = status;
    }
}

void ExportSession::Cancel() {
    if (fmt && headerWritten) av_write_trailer(fmt);
    headerWritten = false;
    CloseAll();
    status = "Export cancelled";
    previewStatus = status;
}

ExportSession gExport;

struct OverlayFeed {
    std::mutex mu;
    std::condition_variable cv;
    std::thread thr;
    bool stop = false;
    bool booted = false;
    int media = -1;
    std::string path;
    float want = -1.0f;
    int epoch = 0;
    std::vector<uint8_t> rgba;
    int w = 0;
    int h = 0;
    float pts = -1.0f;
    bool has = false;
    bool failed = false;
};
static OverlayFeed gOverlay;

static void OverlayThread() {
#ifdef _WIN32
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
    AVFormatContext* fmt = nullptr;
    AVCodecContext* ctx = nullptr;
    AVFrame* frame = nullptr;
    AVPacket* pkt = nullptr;
    SwsContext* sws = nullptr;
    HwDec* hw = nullptr;
    int stream = -1;
    int openMedia = -1;
    std::string openPath;
    int openEpoch = -1;
    int dw = 0, dh = 0;
    std::vector<uint8_t> rgba;
    float lastPts = -1.0f;
    bool png = false;
    auto closeDec = [&]() {
        if (sws) { sws_freeContext(sws); sws = nullptr; }
        if (pkt) av_packet_free(&pkt);
        if (frame) av_frame_free(&frame);
        if (ctx) avcodec_free_context(&ctx);
        if (hw) { hw->Free(); delete hw; hw = nullptr; }
        if (fmt) avformat_close_input(&fmt);
        stream = -1;
        openMedia = -1;
        openPath.clear();
        openEpoch = -1;
        dw = 0;
        dh = 0;
        rgba.clear();
        lastPts = -1.0f;
    };
    while (true) {
        int wantMedia = -1;
        std::string wantPath;
        float want = -1.0f;
        int epoch = 0;
        {
            std::unique_lock<std::mutex> lk(gOverlay.mu);
            gOverlay.cv.wait(lk, [&] { return gOverlay.stop || (gOverlay.media >= 0 && gOverlay.want >= 0.0f); });
            if (gOverlay.stop) break;
            wantMedia = gOverlay.media;
            wantPath = gOverlay.path;
            want = gOverlay.want;
            epoch = gOverlay.epoch;
        }
        if (wantMedia != openMedia || wantPath != openPath || epoch != openEpoch) {
            closeDec();
            bool opened = avformat_open_input(&fmt, wantPath.c_str(), nullptr, nullptr) >= 0
                && avformat_find_stream_info(fmt, nullptr) >= 0;
            stream = -1;
            if (opened) {
                for (unsigned i = 0; i < fmt->nb_streams; i++) {
                    if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO) { stream = (int)i; break; }
                }
            }
            const AVCodec* codec = (opened && stream >= 0) ? avcodec_find_decoder(fmt->streams[stream]->codecpar->codec_id) : nullptr;
            const char* how = "CPU";
            if (!opened || stream < 0 || !codec || !OpenDecoder(ctx, codec, fmt->streams[stream]->codecpar, hw, how, false)) {
                closeDec();
                std::unique_lock<std::mutex> lk(gOverlay.mu);
                if (gOverlay.epoch == epoch) gOverlay.failed = true;
                gOverlay.cv.wait(lk, [&] { return gOverlay.stop || gOverlay.epoch != epoch; });
                continue;
            }
            frame = av_frame_alloc();
            pkt = av_packet_alloc();
            if (!frame || !pkt) {
                closeDec();
                continue;
            }
            openMedia = wantMedia;
            openPath = wantPath;
            openEpoch = epoch;
            png = PathIsPng(wantPath);
            lastPts = -1.0f;
            int64_t ts = (int64_t)(std::max(0.0f, want) / av_q2d(fmt->streams[stream]->time_base));
            av_seek_frame(fmt, stream, ts, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(ctx);
        } else if (lastPts < 0.0f || want + 0.12f < lastPts || want > lastPts + 1.5f) {
            int64_t ts = (int64_t)(std::max(0.0f, want) / av_q2d(fmt->streams[stream]->time_base));
            av_seek_frame(fmt, stream, ts, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(ctx);
            lastPts = -1.0f;
        }
        int produced = 0;
        int reads = 0;
        while (reads < 48 && produced < 8) {
            {
                std::lock_guard<std::mutex> lk(gOverlay.mu);
                if (gOverlay.stop || gOverlay.epoch != epoch) break;
                if (gOverlay.want > want) want = gOverlay.want;
            }
            if (lastPts >= 0.0f && lastPts + 0.03f >= want) break;
            if (av_read_frame(fmt, pkt) < 0) break;
            reads++;
            if (pkt->stream_index != stream) { av_packet_unref(pkt); continue; }
            int send = avcodec_send_packet(ctx, pkt);
            av_packet_unref(pkt);
            if (send < 0 && send != AVERROR(EAGAIN)) continue;
            while (avcodec_receive_frame(ctx, frame) == 0) {
                AVFrame* src = DownloadFrame(hw, frame);
                if (!src || src->width <= 0 || src->height <= 0) continue;
                if (!sws || dw < 2 || dh < 2) {
                    int edge = std::max(src->width, src->height);
                    dw = src->width;
                    dh = src->height;
                    if (edge > 960) {
                        double s = 960.0 / (double)edge;
                        dw = std::max(2, (int)std::lround(src->width * s) & ~1);
                        dh = std::max(2, (int)std::lround(src->height * s) & ~1);
                    }
                    if (sws) { sws_freeContext(sws); sws = nullptr; }
                    sws = sws_getContext(src->width, src->height, (AVPixelFormat)src->format, dw, dh, AV_PIX_FMT_RGBA,
                                         SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
                    if (sws && png) KeepSwsAlpha(sws);
                    rgba.assign((size_t)dw * (size_t)dh * 4, 0);
                }
                if (!sws || rgba.empty()) continue;
                uint8_t* dstData[1] = { rgba.data() };
                int dstLines[1] = { dw * 4 };
                sws_scale(sws, src->data, src->linesize, 0, src->height, dstData, dstLines);
                if (!png) OpaqueIfNoAlpha(rgba.data(), dw, dh, dw * 4, (AVPixelFormat)src->format);
                float pts = lastPts < 0.0f ? want : lastPts + 0.033f;
                if (frame->best_effort_timestamp != AV_NOPTS_VALUE)
                    pts = (float)(frame->best_effort_timestamp * av_q2d(fmt->streams[stream]->time_base));
                if (lastPts >= 0.0f && pts + 0.02f < lastPts) continue;
                lastPts = pts;
                {
                    std::lock_guard<std::mutex> lk(gOverlay.mu);
                    if (gOverlay.epoch == epoch) {
                        gOverlay.rgba = rgba;
                        gOverlay.w = dw;
                        gOverlay.h = dh;
                        gOverlay.pts = pts;
                        gOverlay.has = true;
                        gOverlay.failed = false;
                    }
                }
                produced++;
                if (pts + 0.03f >= want) break;
            }
            if (lastPts >= 0.0f && lastPts + 0.03f >= want) break;
        }
        {
            std::unique_lock<std::mutex> lk(gOverlay.mu);
            if (gOverlay.stop) break;
            bool caught = lastPts >= 0.0f && gOverlay.want <= lastPts + 0.03f;
            if (gOverlay.epoch == epoch && (produced == 0 || caught)) {
                gOverlay.cv.wait_for(lk, std::chrono::milliseconds(produced == 0 ? 12 : 8), [&] {
                    if (gOverlay.stop || gOverlay.epoch != epoch) return true;
                    return caught && gOverlay.want > lastPts + 0.03f;
                });
            }
        }
    }
    closeDec();
#ifdef _WIN32
    CoUninitialize();
#endif
}

static void OverlayRequest(int mediaId, const std::string& path, float mediaT) {
    if (mediaId < 0 || path.empty() || IsSolidPath(path)) return;
    std::lock_guard<std::mutex> lk(gOverlay.mu);
    bool changed = gOverlay.media != mediaId || gOverlay.path != path;
    gOverlay.media = mediaId;
    gOverlay.path = path;
    gOverlay.want = mediaT < 0.0f ? 0.0f : mediaT;
    if (changed) {
        gOverlay.epoch++;
        gOverlay.has = false;
        gOverlay.failed = false;
        gOverlay.pts = -1.0f;
    }
    if (!gOverlay.booted) {
        gOverlay.booted = true;
        gOverlay.thr = std::thread(OverlayThread);
    }
    gOverlay.cv.notify_all();
}

static bool OverlayPublish(VideoPlayer* p, int mediaId, float mediaT) {
    if (!p || mediaId < 0) return false;
    std::vector<uint8_t> copy;
    int w = 0, h = 0;
    float pts = -1.0f;
    {
        std::lock_guard<std::mutex> lk(gOverlay.mu);
        if (!gOverlay.has || gOverlay.media != mediaId || gOverlay.rgba.empty()) return false;
        if (gOverlay.pts > mediaT + 0.20f) return false;
        copy = gOverlay.rgba;
        w = gOverlay.w;
        h = gOverlay.h;
        pts = gOverlay.pts;
    }
    if (w < 2 || h < 2 || !p->ShowRGBA(copy.data(), w, h)) return false;
    p->lastPts = pts;
    return true;
}

static bool OverlayFailed() {
    std::lock_guard<std::mutex> lk(gOverlay.mu);
    return gOverlay.failed && !gOverlay.has;
}

static void OverlayStop() {
    {
        std::lock_guard<std::mutex> lk(gOverlay.mu);
        gOverlay.stop = true;
        gOverlay.cv.notify_all();
    }
    if (gOverlay.thr.joinable()) gOverlay.thr.join();
}

void EnsurePlayerForClip(int clipIdx);

void SyncPreview(int topClip, float dt) {
    bool playing = isPlaying && !draggingPlayhead && !previewScrub;
    if (topClip < 0 || !player) {
        if (playing) currentTime += dt;
        PumpAudio();
        return;
    }
    int mid = clips[topClip].mediaId;
    bool image = mid >= 0 && mid < (int)media.size() && media[mid].type == "image";
    if (playing) currentTime += dt;
    float speed = RampSpeedAt(clips[topClip], ClipLocalTime(topClip, currentTime));
    float mediaT = image ? 0.0f : ClipMediaAt(clips[topClip], ClipLocalTime(topClip, currentTime));
    if (gRam.Present(player, mid, mediaT)) {
        shownLocal = mediaT;
        char buf[128];
        int cachePct = gRam.Percent();
        int cacheMb = (int)(gRam.usedBytes.load() >> 20);
        const char* tag = gRam.MemoryFull() ? "mem full" : (cachePct >= 99 ? "cached" : "loading");
        snprintf(buf, sizeof(buf), "RAM %dMB %dx%d  %s %d%%", cacheMb, player->width, player->height, tag, cachePct);
        previewStatus = buf;
        PumpAudio();
        return;
    }
    if (!(player->fmtCtx || (player->still && player->hasFrame)) && mid >= 0 && mid < (int)media.size()
        && media[mid].type != "image" && media[mid].type != "audio" && !IsSolidPath(media[mid].path)) {
        OverlayRequest(mid, media[mid].path, mediaT);
        if (OverlayPublish(player, mid, mediaT)) {
            shownLocal = mediaT;
            playerFileId = mid;
            playingMediaId = mid;
            playingClip = topClip;
            previewStatus = "Live";
            PumpAudio();
            return;
        }
    }
    if (playing && gRam.BusyNear(mid, mediaT)) {
        if (playerFileId == mid && player->fmtCtx && player->lastPts >= 0.0) {
            float behind = mediaT - (float)player->lastPts;
            if (behind > 0.02f && behind < 0.50f) player->GrabFrame();
        }
        PumpAudio();
        return;
    }
    if (playerFileId != mid) {
        EnsurePlayerForClip(topClip);
        if (player && gRam.Present(player, mid, mediaT)) {
            shownLocal = mediaT;
            PumpAudio();
            return;
        }
        if (playerFileId != mid || !player || (!player->fmtCtx && !player->still)) {
            PumpAudio();
            return;
        }
    }
    if (!player->fmtCtx) {
        if (player->still && player->hasFrame) previewStatus = "Solid";
        PumpAudio();
        return;
    }
    if (image) {
        if (!player->hasFrame) {
            player->Seek(0);
            player->GrabFrame();
        }
        previewStatus = "Image";
        PumpAudio();
        return;
    }
    if (!playing && player->hasFrame && std::fabs(mediaT - shownLocal) <= 0.04f) {
        PumpAudio();
        return;
    }
    float gap = (topClip >= 0 && topClip < (int)clips.size() && clips[topClip].reverse) ? 0.045f : 0.12f;
    bool ahead = player->lastPts >= 0.0 && mediaT + gap < (float)player->lastPts;
    if (player->lastPts < 0.0 || ahead || (!playing && player->hasFrame && std::fabs(mediaT - (float)player->lastPts) > 0.05f)) {
        player->Seek(std::max(0.0f, mediaT));
        player->GrabFrame();
    }
    int limit = 2;
    if (player->lastPts < 0.0 || (float)player->lastPts + 0.08f < mediaT) {
        int need = 8;
        if (player->lastPts >= 0.0) {
            need = (int)((mediaT - (float)player->lastPts) * 40.0f) + 4;
            if (need < 8) need = 8;
            if (need > 24) need = 24;
        }
        limit = playing ? need : 400;
    }
    int guard = 0;
    while (player->lastPts >= 0.0 && (float)player->lastPts + 0.0005f < mediaT && guard < limit) {
        if (!player->GrabFrame()) break;
        guard++;
    }
    shownLocal = mediaT;
    if (player->hasFrame) {
        char buf[128];
        snprintf(buf, sizeof(buf), "%s %dx%d  x%.2g  cache %dMB", player->decName, player->width, player->height, speed, (int)(gRam.usedBytes.load() >> 20));
        previewStatus = buf;
    }
    PumpAudio();
}

static void SyncHeld(VideoPlayer*& slot, int& slotClip, int& slotMedia, float& slotShown, int clipIdx, float timelineT) {
    if (clipIdx < 0 || clipIdx >= (int)clips.size()) return;
    int mid = clips[clipIdx].mediaId;
    if (mid < 0 || mid >= (int)media.size()) return;
    if (!slot) slot = new VideoPlayer();
    bool image = media[mid].type == "image";
    float mediaT = image ? 0.0f : ClipMediaAt(clips[clipIdx], ClipLocalTime(clipIdx, timelineT));
    if (gRam.Present(slot, mid, mediaT)) {
        slotClip = clipIdx;
        slotMedia = mid;
        slotShown = mediaT;
        bool close = image || std::fabs((float)slot->lastPts - mediaT) <= 0.045f;
        if (close) return;
    }
    if (isPlaying && gRam.BusyNear(mid, mediaT)) {
        if (slot->fmtCtx && slot->lastPts >= 0.0) {
            float behind = mediaT - (float)slot->lastPts;
            if (behind > 0.02f && behind < 0.50f) slot->GrabFrame();
        }
        return;
    }
    bool sideReady = slot->fmtCtx || (slot->still && slot->hasFrame);
    if (slotClip != clipIdx || slotMedia != mid || !sideReady) {
        if (playerNext && nextClipIdx == clipIdx && nextMediaId == mid && playerNext->fmtCtx && playerNext->hasFrame) {
            VideoPlayer* old = slot;
            slot = playerNext;
            playerNext = nullptr;
            slotMedia = mid;
            nextMediaId = -1;
            nextClipIdx = -1;
            slotShown = -1000.0f;
            if (old && old != slot) { old->Close(); delete old; }
        } else if (!slot->Open(media[mid].path)) {
            return;
        } else {
            slotMedia = mid;
            slotShown = -1000.0f;
        }
        slotClip = clipIdx;
    }
    if (media[mid].type == "image") {
        if (!slot->hasFrame) {
            slot->Seek(0);
            slot->GrabFrame();
        }
        return;
    }
    float gap = (clipIdx >= 0 && clipIdx < (int)clips.size() && clips[clipIdx].reverse) ? 0.045f : 0.08f;
    bool ahead = slot->lastPts >= 0.0 && mediaT + gap < (float)slot->lastPts;
    bool behind = slot->lastPts < 0.0 || (float)slot->lastPts + 0.08f < mediaT;
    if (isPlaying) {
        if (slot->lastPts < 0.0 || ahead || (float)slot->lastPts + 1.0f < mediaT) {
            slot->Seek(std::max(0.0f, mediaT));
            slot->GrabFrame();
        }
    } else if (ahead || behind) {
        if (slot->lastPts < 0.0 || ahead || (float)slot->lastPts + 0.20f < mediaT)
            slot->Seek(std::max(0.0f, mediaT));
        slot->GrabFrame();
    }
    int guard = 0;
    int cap = isPlaying ? 8 : 80;
    if (isPlaying && slot->lastPts >= 0.0) {
        float jump = mediaT - (float)slot->lastPts;
        if (jump > 0.08f) {
            int need = (int)(jump * 40.0f) + 4;
            if (need > 24) need = 24;
            if (need > cap) cap = need;
        }
    }
    while (slot->lastPts >= 0.0 && (float)slot->lastPts + 0.0005f < mediaT && guard < cap) {
        if (!slot->GrabFrame()) break;
        guard++;
    }
    slotShown = mediaT;
}

void SyncSide(int clipIdx, float timelineT) {
    SyncHeld(playerB, playingClipB, playingMediaIdB, shownLocalB, clipIdx, timelineT);
}

void SyncUnder(int clipIdx, float timelineT) {
    SyncHeld(playerUnder, playingClipUnder, playingMediaIdUnder, shownLocalUnder, clipIdx, timelineT);
}


#endif

static GLuint gradeProgram = 0;
static int gradeReady = 0;
static int uTex = -1, uTexel = -1, uLight = -1, uContrast = -1, uWarm = -1, uTint = -1, uSat = -1, uShadow = -1, uGrain = -1, uSharp = -1, uTime = -1, uAlpha = -1;

typedef unsigned int (APIENTRY *PFN_glCreateShader_t)(unsigned int);
typedef void (APIENTRY *PFN_glShaderSource_t)(unsigned int, int, const char* const*, const int*);
typedef void (APIENTRY *PFN_glCompileShader_t)(unsigned int);
typedef unsigned int (APIENTRY *PFN_glCreateProgram_t)(void);
typedef void (APIENTRY *PFN_glAttachShader_t)(unsigned int, unsigned int);
typedef void (APIENTRY *PFN_glLinkProgram_t)(unsigned int);
typedef void (APIENTRY *PFN_glDeleteShader_t)(unsigned int);
typedef void (APIENTRY *PFN_glGetShaderiv_t)(unsigned int, unsigned int, int*);
typedef void (APIENTRY *PFN_glGetProgramiv_t)(unsigned int, unsigned int, int*);
typedef int (APIENTRY *PFN_glGetUniformLocation_t)(unsigned int, const char*);
typedef void (APIENTRY *PFN_glUniform1f_t)(int, float);
typedef void (APIENTRY *PFN_glUniform1i_t)(int, int);
typedef void (APIENTRY *PFN_glUniform2f_t)(int, float, float);

static PFN_glCreateShader_t pCreateShader = nullptr;
static PFN_glShaderSource_t pShaderSource = nullptr;
static PFN_glCompileShader_t pCompileShader = nullptr;
static PFN_glCreateProgram_t pCreateProgram = nullptr;
static PFN_glAttachShader_t pAttachShader = nullptr;
static PFN_glLinkProgram_t pLinkProgram = nullptr;
static PFN_glDeleteShader_t pDeleteShader = nullptr;
static PFN_glGetShaderiv_t pGetShaderiv = nullptr;
static PFN_glGetProgramiv_t pGetProgramiv = nullptr;
static PFN_glGetUniformLocation_t pGetUniform = nullptr;
static PFN_glUniform1f_t pUniform1f = nullptr;
static PFN_glUniform1i_t pUniform1i = nullptr;
static PFN_glUniform2f_t pUniform2f = nullptr;

static bool CompileStage(unsigned int type, const char* src, unsigned int& out) {
    out = pCreateShader(type);
    pShaderSource(out, 1, &src, nullptr);
    pCompileShader(out);
    int ok = 0;
    pGetShaderiv(out, 0x8B81, &ok);
    return ok == 1;
}

static bool EnsureGrade() {
    if (gradeReady == 1) return gradeProgram != 0;
    if (gradeReady == -1) return false;
    gradeReady = -1;
    if (!pglUseProgram) return false;
    pCreateShader = (PFN_glCreateShader_t)SDL_GL_GetProcAddress("glCreateShader");
    pShaderSource = (PFN_glShaderSource_t)SDL_GL_GetProcAddress("glShaderSource");
    pCompileShader = (PFN_glCompileShader_t)SDL_GL_GetProcAddress("glCompileShader");
    pCreateProgram = (PFN_glCreateProgram_t)SDL_GL_GetProcAddress("glCreateProgram");
    pAttachShader = (PFN_glAttachShader_t)SDL_GL_GetProcAddress("glAttachShader");
    pLinkProgram = (PFN_glLinkProgram_t)SDL_GL_GetProcAddress("glLinkProgram");
    pDeleteShader = (PFN_glDeleteShader_t)SDL_GL_GetProcAddress("glDeleteShader");
    pGetShaderiv = (PFN_glGetShaderiv_t)SDL_GL_GetProcAddress("glGetShaderiv");
    pGetProgramiv = (PFN_glGetProgramiv_t)SDL_GL_GetProcAddress("glGetProgramiv");
    pGetUniform = (PFN_glGetUniformLocation_t)SDL_GL_GetProcAddress("glGetUniformLocation");
    pUniform1f = (PFN_glUniform1f_t)SDL_GL_GetProcAddress("glUniform1f");
    pUniform1i = (PFN_glUniform1i_t)SDL_GL_GetProcAddress("glUniform1i");
    pUniform2f = (PFN_glUniform2f_t)SDL_GL_GetProcAddress("glUniform2f");
    if (!pCreateShader || !pShaderSource || !pCompileShader || !pCreateProgram || !pAttachShader || !pLinkProgram || !pGetShaderiv || !pGetProgramiv || !pGetUniform || !pUniform1f || !pUniform1i || !pUniform2f)
        return false;
    const char* vs =
        "#version 130\n"
        "varying vec2 vUV;\n"
        "void main() {\n"
        "    gl_Position = ftransform();\n"
        "    vUV = gl_MultiTexCoord0.xy;\n"
        "}\n";
    const char* fs =
        "#version 130\n"
        "varying vec2 vUV;\n"
        "uniform sampler2D tex;\n"
        "uniform vec2 texel;\n"
        "uniform float light, contrast, warmth, tint, sat, shadow, grain, sharp, time, alpha;\n"
        "void main() {\n"
        "    vec4 c = texture2D(tex, vUV);\n"
        "    if (sharp > 0.001) {\n"
        "        vec3 blur = (texture2D(tex, vUV + vec2(texel.x, 0.0)).rgb +\n"
        "                     texture2D(tex, vUV - vec2(texel.x, 0.0)).rgb +\n"
        "                     texture2D(tex, vUV + vec2(0.0, texel.y)).rgb +\n"
        "                     texture2D(tex, vUV - vec2(0.0, texel.y)).rgb) * 0.25;\n"
        "        c.rgb += (c.rgb - blur) * sharp * 1.6;\n"
        "    }\n"
        "    float l = dot(c.rgb, vec3(0.299, 0.587, 0.114));\n"
        "    float shw = 1.0 - smoothstep(0.0, 0.5, l);\n"
        "    c.rgb += shadow * 0.35 * shw;\n"
        "    float ct = 1.0 + contrast * 1.35;\n"
        "    c.rgb = (c.rgb - 0.5) * ct + 0.5;\n"
        "    c.rgb += light * 0.45;\n"
        "    l = dot(c.rgb, vec3(0.299, 0.587, 0.114));\n"
        "    c.rgb = mix(vec3(l), c.rgb, 1.0 + sat);\n"
        "    c.r += warmth * 0.18; c.g += warmth * 0.05; c.b -= warmth * 0.18;\n"
        "    c.g += tint * 0.16; c.r -= tint * 0.08; c.b -= tint * 0.08;\n"
        "    if (grain > 0.001) {\n"
        "        float n = fract(sin(dot(gl_FragCoord.xy + vec2(time * 13.1, time * 7.7), vec2(12.9898, 78.233))) * 43758.5453);\n"
        "        l = clamp(dot(c.rgb, vec3(0.299, 0.587, 0.114)), 0.0, 1.0);\n"
        "        float mid = clamp(1.0 - abs(l - 0.45) * 1.7, 0.15, 1.0);\n"
        "        c.rgb += (n - 0.5) * grain * 0.28 * mid;\n"
        "    }\n"
        "    c.rgb = clamp(c.rgb, 0.0, 1.0);\n"
        "    gl_FragColor = vec4(c.rgb, c.a * alpha);\n"
        "}\n";
    unsigned int vert = 0, frag = 0;
    if (!CompileStage(0x8B31, vs, vert) || !CompileStage(0x8B30, fs, frag)) {
        if (pDeleteShader) {
            if (vert) pDeleteShader(vert);
            if (frag) pDeleteShader(frag);
        }
        return false;
    }
    gradeProgram = pCreateProgram();
    pAttachShader(gradeProgram, vert);
    pAttachShader(gradeProgram, frag);
    pLinkProgram(gradeProgram);
    int ok = 0;
    pGetProgramiv(gradeProgram, 0x8B82, &ok);
    if (pDeleteShader) { pDeleteShader(vert); pDeleteShader(frag); }
    if (!ok) { gradeProgram = 0; return false; }
    uTex = pGetUniform(gradeProgram, "tex");
    uTexel = pGetUniform(gradeProgram, "texel");
    uLight = pGetUniform(gradeProgram, "light");
    uContrast = pGetUniform(gradeProgram, "contrast");
    uWarm = pGetUniform(gradeProgram, "warmth");
    uTint = pGetUniform(gradeProgram, "tint");
    uSat = pGetUniform(gradeProgram, "sat");
    uShadow = pGetUniform(gradeProgram, "shadow");
    uGrain = pGetUniform(gradeProgram, "grain");
    uSharp = pGetUniform(gradeProgram, "sharp");
    uTime = pGetUniform(gradeProgram, "time");
    uAlpha = pGetUniform(gradeProgram, "alpha");
    gradeReady = 1;
    return true;
}

static bool BindGrade(const BusSegment& s, int tw, int th, float alpha) {
    if (!BusActive(s) || !EnsureGrade()) return false;
    pglUseProgram(gradeProgram);
    if (uTex >= 0) pUniform1i(uTex, 0);
    if (uTexel >= 0) pUniform2f(uTexel, tw > 0 ? 1.0f / (float)tw : 0.0f, th > 0 ? 1.0f / (float)th : 0.0f);
    if (uLight >= 0) pUniform1f(uLight, s.lightness);
    if (uContrast >= 0) pUniform1f(uContrast, s.contrast);
    if (uWarm >= 0) pUniform1f(uWarm, s.warmth);
    if (uTint >= 0) pUniform1f(uTint, s.tint);
    if (uSat >= 0) pUniform1f(uSat, s.saturation);
    if (uShadow >= 0) pUniform1f(uShadow, s.shadow);
    if (uGrain >= 0) pUniform1f(uGrain, s.grain);
    if (uSharp >= 0) pUniform1f(uSharp, s.sharpen);
    if (uTime >= 0) pUniform1f(uTime, currentTime);
    if (uAlpha >= 0) pUniform1f(uAlpha, alpha);
    return true;
}

static GLuint maskProgram = 0;
static int maskReady = 0;
static int mTex = -1, mShape = -1, mTexel = -1, mAlpha = -1, mBlur = -1, mN = -1;
static int mLight = -1, mContrast = -1, mWarm = -1, mTint = -1, mSat = -1, mShadow = -1, mGrain = -1, mSharp = -1, mTime = -1;
static int mK[4] = {-1, -1, -1, -1};
static int mX[4] = {-1, -1, -1, -1};
static int mY[4] = {-1, -1, -1, -1};
static int mS[4] = {-1, -1, -1, -1};
static int mA[4] = {-1, -1, -1, -1};
static int mF[4] = {-1, -1, -1, -1};
static int mB[4] = {-1, -1, -1, -1};
static int mO[4] = {-1, -1, -1, -1};

static bool EnsureMask() {
    if (maskReady == 1) return maskProgram != 0;
    if (maskReady == -1) return false;
    maskReady = -1;
    if (!EnsureGrade() && !pCreateShader) return false;
    if (!pCreateShader) return false;
    const char* vs =
        "#version 130\n"
        "varying vec2 vUV;\n"
        "void main(){ gl_Position = ftransform(); vUV = gl_MultiTexCoord0.xy; }\n";
    const char* fs =
        "#version 130\n"
        "varying vec2 vUV;\n"
        "uniform sampler2D tex;\n"
        "uniform sampler2D shape;\n"
        "uniform vec2 texel;\n"
        "uniform float alpha, blur, mN;\n"
        "uniform float light, contrast, warmth, tint, sat, shadow, grain, sharp, time;\n"
        "uniform float k0, x0, y0, s0, a0, f0, b0, o0;\n"
        "uniform float k1, x1, y1, s1, a1, f1, b1, o1;\n"
        "uniform float k2, x2, y2, s2, a2, f2, b2, o2;\n"
        "uniform float k3, x3, y3, s3, a3, f3, b3, o3;\n"
        "float shapeCov(float kind, float su, float sv) {\n"
        "    if (su < 0.0 || su > 1.0 || sv < 0.0 || sv > 1.0) return 0.0;\n"
        "    float col = mod(floor(kind + 0.5), 8.0);\n"
        "    float row = floor(floor(kind + 0.5) / 8.0);\n"
        "    return texture2D(shape, vec2((col + su) / 8.0, (row + sv) / 4.0)).a;\n"
        "}\n"
        "float shapeSoft(float k, float su, float sv, float rad) {\n"
        "    float acc = shapeCov(k, su, sv);\n"
        "    if (rad <= 0.0008) return acc;\n"
        "    acc += shapeCov(k, su + rad, sv) + shapeCov(k, su - rad, sv);\n"
        "    acc += shapeCov(k, su, sv + rad) + shapeCov(k, su, sv - rad);\n"
        "    float d = rad * 0.7071;\n"
        "    acc += shapeCov(k, su + d, sv + d) + shapeCov(k, su - d, sv + d);\n"
        "    acc += shapeCov(k, su + d, sv - d) + shapeCov(k, su - d, sv - d);\n"
        "    return acc * 0.111111;\n"
        "}\n"
        "float one(float k, float x, float y, float sz, float asp, float fe, float bd, float bo) {\n"
        "    float px = (vUV.x - (0.5 + x * 0.5)) / max(0.02, sz * max(0.15, asp));\n"
        "    float py = (vUV.y - (0.5 + y * 0.5)) / max(0.02, sz);\n"
        "    float su = px * 0.5 + 0.5;\n"
        "    float sv = py * 0.5 + 0.5;\n"
        "    float c = shapeCov(k, su, sv);\n"
        "    float fr = clamp(fe, 0.0, 0.45) * 0.14;\n"
        "    if (fr > 0.004) c = (c + shapeCov(k, su + fr, sv) + shapeCov(k, su - fr, sv) + shapeCov(k, su, sv + fr) + shapeCov(k, su, sv - fr)) * 0.2;\n"
        "    c = clamp(c, 0.0, 1.0);\n"
        "    float rad = max(fr, clamp(bd, 0.0, 1.0) * 0.30);\n"
        "    float skirt = rad > 0.004 ? shapeSoft(k, su, sv, rad) : c;\n"
        "    float g = smoothstep(0.02, 0.98, skirt);\n"
        "    float core = smoothstep(0.78, 0.98, c);\n"
        "    return clamp(max(core, g * clamp(bo, 0.0, 1.0)), 0.0, 1.0);\n"
        "}\n"
        "void main() {\n"
        "    vec3 acc = vec3(0.0);\n"
        "    float rad = blur * 0.045;\n"
        "    float wsum = 0.0;\n"
        "    for (int iy = -1; iy <= 1; iy++) {\n"
        "        for (int ix = -1; ix <= 1; ix++) {\n"
        "            float w = (ix == 0 && iy == 0) ? 1.0 : 0.55;\n"
        "            acc += texture2D(tex, vUV + vec2(float(ix), float(iy)) * rad).rgb * w;\n"
        "            wsum += w;\n"
        "        }\n"
        "    }\n"
        "    vec4 c = vec4(acc / wsum, texture2D(tex, vUV).a);\n"
        "    if (sharp > 0.001) {\n"
        "        vec3 b = (texture2D(tex, vUV + vec2(texel.x, 0.0)).rgb + texture2D(tex, vUV - vec2(texel.x, 0.0)).rgb\n"
        "                + texture2D(tex, vUV + vec2(0.0, texel.y)).rgb + texture2D(tex, vUV - vec2(0.0, texel.y)).rgb) * 0.25;\n"
        "        c.rgb += (c.rgb - b) * sharp * 1.6;\n"
        "    }\n"
        "    float l = dot(c.rgb, vec3(0.299, 0.587, 0.114));\n"
        "    float shw = 1.0 - smoothstep(0.0, 0.5, l);\n"
        "    c.rgb += shadow * 0.35 * shw;\n"
        "    float ct = 1.0 + contrast * 1.35;\n"
        "    c.rgb = (c.rgb - 0.5) * ct + 0.5;\n"
        "    c.rgb += light * 0.45;\n"
        "    l = dot(c.rgb, vec3(0.299, 0.587, 0.114));\n"
        "    c.rgb = mix(vec3(l), c.rgb, 1.0 + sat);\n"
        "    c.r += warmth * 0.18; c.g += warmth * 0.05; c.b -= warmth * 0.18;\n"
        "    c.g += tint * 0.16; c.r -= tint * 0.08; c.b -= tint * 0.08;\n"
        "    if (grain > 0.001) {\n"
        "        float n = fract(sin(dot(gl_FragCoord.xy + vec2(time * 13.1, time * 7.7), vec2(12.9898, 78.233))) * 43758.5453);\n"
        "        l = clamp(dot(c.rgb, vec3(0.299, 0.587, 0.114)), 0.0, 1.0);\n"
        "        float mid = clamp(1.0 - abs(l - 0.45) * 1.7, 0.15, 1.0);\n"
        "        c.rgb += (n - 0.5) * grain * 0.28 * mid;\n"
        "    }\n"
        "    c.rgb = clamp(c.rgb, 0.0, 1.0);\n"
        "    float cover = 0.0;\n"
        "    if (mN > 0.5) cover = max(cover, one(k0, x0, y0, s0, a0, f0, b0, o0));\n"
        "    if (mN > 1.5) cover = max(cover, one(k1, x1, y1, s1, a1, f1, b1, o1));\n"
        "    if (mN > 2.5) cover = max(cover, one(k2, x2, y2, s2, a2, f2, b2, o2));\n"
        "    if (mN > 3.5) cover = max(cover, one(k3, x3, y3, s3, a3, f3, b3, o3));\n"
        "    if (mN < 0.5) cover = 1.0;\n"
        "    gl_FragColor = vec4(c.rgb, c.a * alpha * cover);\n"
        "}\n";
    unsigned int vert = 0, frag = 0;
    if (!CompileStage(0x8B31, vs, vert) || !CompileStage(0x8B30, fs, frag)) {
        if (pDeleteShader) {
            if (vert) pDeleteShader(vert);
            if (frag) pDeleteShader(frag);
        }
        return false;
    }
    maskProgram = pCreateProgram();
    pAttachShader(maskProgram, vert);
    pAttachShader(maskProgram, frag);
    pLinkProgram(maskProgram);
    int ok = 0;
    pGetProgramiv(maskProgram, 0x8B82, &ok);
    if (pDeleteShader) { pDeleteShader(vert); pDeleteShader(frag); }
    if (!ok) { maskProgram = 0; return false; }
    mTex = pGetUniform(maskProgram, "tex");
    mShape = pGetUniform(maskProgram, "shape");
    mTexel = pGetUniform(maskProgram, "texel");
    mAlpha = pGetUniform(maskProgram, "alpha");
    mBlur = pGetUniform(maskProgram, "blur");
    mN = pGetUniform(maskProgram, "mN");
    mLight = pGetUniform(maskProgram, "light");
    mContrast = pGetUniform(maskProgram, "contrast");
    mWarm = pGetUniform(maskProgram, "warmth");
    mTint = pGetUniform(maskProgram, "tint");
    mSat = pGetUniform(maskProgram, "sat");
    mShadow = pGetUniform(maskProgram, "shadow");
    mGrain = pGetUniform(maskProgram, "grain");
    mSharp = pGetUniform(maskProgram, "sharp");
    mTime = pGetUniform(maskProgram, "time");
    const char* ks[] = {"k0", "k1", "k2", "k3"};
    const char* xs[] = {"x0", "x1", "x2", "x3"};
    const char* ys[] = {"y0", "y1", "y2", "y3"};
    const char* ss[] = {"s0", "s1", "s2", "s3"};
    const char* as[] = {"a0", "a1", "a2", "a3"};
    const char* featherNames[] = {"f0", "f1", "f2", "f3"};
    const char* borderNames[] = {"b0", "b1", "b2", "b3"};
    const char* opNames[] = {"o0", "o1", "o2", "o3"};
    for (int i = 0; i < 4; i++) {
        mK[i] = pGetUniform(maskProgram, ks[i]);
        mX[i] = pGetUniform(maskProgram, xs[i]);
        mY[i] = pGetUniform(maskProgram, ys[i]);
        mS[i] = pGetUniform(maskProgram, ss[i]);
        mA[i] = pGetUniform(maskProgram, as[i]);
        mF[i] = pGetUniform(maskProgram, featherNames[i]);
        mB[i] = pGetUniform(maskProgram, borderNames[i]);
        mO[i] = pGetUniform(maskProgram, opNames[i]);
    }
    maskReady = 1;
    return true;
}

typedef void (APIENTRY *PFN_glActiveTexture_t)(unsigned int);
static PFN_glActiveTexture_t pActiveTex = nullptr;

static void BindShapeUnit() {
    if (!pActiveTex) pActiveTex = (PFN_glActiveTexture_t)SDL_GL_GetProcAddress("glActiveTexture");
    GLuint atlas = MaskAtlasTex();
    if (!atlas || !pActiveTex) return;
    pActiveTex(0x84C1);
    glBindTexture(GL_TEXTURE_2D, atlas);
    pActiveTex(0x84C0);
}

static bool BindMask(const ClipMask* masks, int n, int tw, int th, float alpha) {
    if (!masks || n < 1 || !EnsureMask() || !MaskAtlasTex()) return false;
    if (n > 4) n = 4;
    float blur = 0.0f;
    for (int i = 0; i < n; i++) if (masks[i].blur > blur) blur = masks[i].blur;
    const BusSegment* g = activeGrade;
    pglUseProgram(maskProgram);
    if (mTex >= 0) pUniform1i(mTex, 0);
    if (mShape >= 0) pUniform1i(mShape, 1);
    BindShapeUnit();
    if (mTexel >= 0) pUniform2f(mTexel, tw > 0 ? 1.0f / (float)tw : 0.0f, th > 0 ? 1.0f / (float)th : 0.0f);
    if (mAlpha >= 0) pUniform1f(mAlpha, alpha);
    if (mBlur >= 0) pUniform1f(mBlur, blur);
    if (mN >= 0) pUniform1f(mN, (float)n);
    if (mLight >= 0) pUniform1f(mLight, g ? g->lightness : 0.0f);
    if (mContrast >= 0) pUniform1f(mContrast, g ? g->contrast : 0.0f);
    if (mWarm >= 0) pUniform1f(mWarm, g ? g->warmth : 0.0f);
    if (mTint >= 0) pUniform1f(mTint, g ? g->tint : 0.0f);
    if (mSat >= 0) pUniform1f(mSat, g ? g->saturation : 0.0f);
    if (mShadow >= 0) pUniform1f(mShadow, g ? g->shadow : 0.0f);
    if (mGrain >= 0) pUniform1f(mGrain, g ? g->grain : 0.0f);
    if (mSharp >= 0) pUniform1f(mSharp, g ? g->sharpen : 0.0f);
    if (mTime >= 0) pUniform1f(mTime, currentTime);
    for (int i = 0; i < 4; i++) {
        const ClipMask& m = i < n ? masks[i] : masks[0];
        if (mK[i] >= 0) pUniform1f(mK[i], (float)m.kind);
        if (mX[i] >= 0) pUniform1f(mX[i], m.x);
        if (mY[i] >= 0) pUniform1f(mY[i], m.y);
        if (mS[i] >= 0) pUniform1f(mS[i], m.size);
        if (mA[i] >= 0) pUniform1f(mA[i], m.aspect);
        if (mF[i] >= 0) pUniform1f(mF[i], m.feather);
        if (mB[i] >= 0) pUniform1f(mB[i], m.border);
        if (mO[i] >= 0) pUniform1f(mO[i], m.borderOp);
    }
    return true;
}

static GLuint shapeMark = 0;
static int shapeMarkReady = 0;
static int smShape = -1, smKind = -1, smX = -1, smY = -1, smS = -1, smA = -1, smF = -1, smMode = -1;

static bool EnsureShapeMark() {
    if (shapeMarkReady == 1) return shapeMark != 0;
    if (shapeMarkReady < 0) return false;
    shapeMarkReady = -1;
    if (!EnsureMask() && !pCreateShader) return false;
    if (!pCreateShader) return false;
    const char* vs =
        "#version 130\n"
        "varying vec2 vUV;\n"
        "void main(){ gl_Position = ftransform(); vUV = gl_MultiTexCoord0.xy; }\n";
    const char* fs =
        "#version 130\n"
        "varying vec2 vUV;\n"
        "uniform sampler2D shape;\n"
        "uniform float kind, mx, my, sz, asp, fe, mode;\n"
        "float shapeCov(float su, float sv) {\n"
        "    if (su < 0.0 || su > 1.0 || sv < 0.0 || sv > 1.0) return 0.0;\n"
        "    float col = mod(floor(kind + 0.5), 8.0);\n"
        "    float row = floor(floor(kind + 0.5) / 8.0);\n"
        "    return texture2D(shape, vec2((col + su) / 8.0, (row + sv) / 4.0)).a;\n"
        "}\n"
        "void main() {\n"
        "    float px = (vUV.x - (0.5 + mx * 0.5)) / max(0.02, sz * max(0.15, asp));\n"
        "    float py = (vUV.y - (0.5 + my * 0.5)) / max(0.02, sz);\n"
        "    float su = px * 0.5 + 0.5;\n"
        "    float sv = py * 0.5 + 0.5;\n"
        "    float c = shapeCov(su, sv);\n"
        "    float r = clamp(fe, 0.0, 0.45) * 0.14;\n"
        "    if (r > 0.004) c = (c + shapeCov(su + r, sv) + shapeCov(su - r, sv) + shapeCov(su, sv + r) + shapeCov(su, sv - r)) * 0.2;\n"
        "    if (mode < 0.5) {\n"
        "        if (c < 0.42) discard;\n"
        "        gl_FragColor = vec4(1.0);\n"
        "    } else {\n"
        "        gl_FragColor = vec4(1.0, 1.0, 1.0, clamp(c, 0.0, 1.0) * 0.42);\n"
        "    }\n"
        "}\n";
    unsigned int vert = 0, frag = 0;
    if (!CompileStage(0x8B31, vs, vert) || !CompileStage(0x8B30, fs, frag)) {
        if (pDeleteShader) {
            if (vert) pDeleteShader(vert);
            if (frag) pDeleteShader(frag);
        }
        return false;
    }
    shapeMark = pCreateProgram();
    pAttachShader(shapeMark, vert);
    pAttachShader(shapeMark, frag);
    pLinkProgram(shapeMark);
    int ok = 0;
    pGetProgramiv(shapeMark, 0x8B82, &ok);
    if (pDeleteShader) { pDeleteShader(vert); pDeleteShader(frag); }
    if (!ok) { shapeMark = 0; return false; }
    smShape = pGetUniform(shapeMark, "shape");
    smKind = pGetUniform(shapeMark, "kind");
    smX = pGetUniform(shapeMark, "mx");
    smY = pGetUniform(shapeMark, "my");
    smS = pGetUniform(shapeMark, "sz");
    smA = pGetUniform(shapeMark, "asp");
    smF = pGetUniform(shapeMark, "fe");
    smMode = pGetUniform(shapeMark, "mode");
    shapeMarkReady = 1;
    return true;
}

static void DrawShapeMark(const ImVec2 q[4], const ClipMask& m, float mode) {
    if (!EnsureShapeMark() || !MaskAtlasTex()) return;
    pglUseProgram(shapeMark);
    if (smShape >= 0) pUniform1i(smShape, 1);
    BindShapeUnit();
    if (smKind >= 0) pUniform1f(smKind, (float)m.kind);
    if (smX >= 0) pUniform1f(smX, m.x);
    if (smY >= 0) pUniform1f(smY, m.y);
    if (smS >= 0) pUniform1f(smS, m.size);
    if (smA >= 0) pUniform1f(smA, m.aspect);
    if (smF >= 0) pUniform1f(smF, m.feather);
    if (smMode >= 0) pUniform1f(smMode, mode);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(q[0].x, q[0].y);
    glTexCoord2f(1, 0); glVertex2f(q[1].x, q[1].y);
    glTexCoord2f(1, 1); glVertex2f(q[2].x, q[2].y);
    glTexCoord2f(0, 1); glVertex2f(q[3].x, q[3].y);
    glEnd();
}

static GLuint keyProgram = 0;
static int keyReady = 0;
static int kTex = -1, kSim = -1, kSoft = -1, kSpill = -1, kOpacity = -1;

static bool BindKey(float sim, float soft, float spill, float opacity) {
    if (keyReady == -1) return false;
    if (!pglUseProgram) return false;
    if (keyReady == 0) {
        if (!EnsureGrade() && !pCreateShader) return false;
        if (!pCreateShader) { keyReady = -1; return false; }
        const char* vs =
            "#version 130\n"
            "varying vec2 vUV;\n"
            "void main(){ gl_Position = ftransform(); vUV = gl_MultiTexCoord0.xy; }\n";
        const char* fs =
            "#version 130\n"
            "varying vec2 vUV;\n"
            "uniform sampler2D tex;\n"
            "uniform float sim, soft, spill, opacity;\n"
            "void main(){\n"
            "  vec4 c = texture2D(tex, vUV);\n"
            "  float rb = max(c.r, c.b);\n"
            "  float dom = c.g - rb;\n"
            "  float t0 = 0.04 + sim * 0.50;\n"
            "  float t1 = t0 + 0.03 + soft * 0.40;\n"
            "  float k = smoothstep(t0, max(t0 + 0.001, t1), dom);\n"
            "  float peak = max(c.r, max(c.g, c.b));\n"
            "  float guard = 0.18 + min(sim, 0.0) * 0.36;\n"
            "  if (peak > 0.82 && dom < guard) k = 0.0;\n"
            "  vec3 rgb = c.rgb;\n"
            "  rgb.g -= max(0.0, rgb.g - rb) * spill;\n"
            "  gl_FragColor = vec4(clamp(rgb, 0.0, 1.0), (1.0 - k) * c.a * opacity);\n"
            "}\n";
        unsigned int vert = 0, frag = 0;
        if (!CompileStage(0x8B31, vs, vert) || !CompileStage(0x8B30, fs, frag)) { keyReady = -1; return false; }
        keyProgram = pCreateProgram();
        pAttachShader(keyProgram, vert);
        pAttachShader(keyProgram, frag);
        pLinkProgram(keyProgram);
        int ok = 0;
        pGetProgramiv(keyProgram, 0x8B82, &ok);
        if (pDeleteShader) { pDeleteShader(vert); pDeleteShader(frag); }
        if (!ok) { keyReady = -1; keyProgram = 0; return false; }
        kTex = pGetUniform(keyProgram, "tex");
        kSim = pGetUniform(keyProgram, "sim");
        kSoft = pGetUniform(keyProgram, "soft");
        kSpill = pGetUniform(keyProgram, "spill");
        kOpacity = pGetUniform(keyProgram, "opacity");
        keyReady = 1;
    }
    if (!keyProgram) return false;
    pglUseProgram(keyProgram);
    if (kTex >= 0) pUniform1i(kTex, 0);
    if (kSim >= 0) pUniform1f(kSim, sim);
    if (kSoft >= 0) pUniform1f(kSoft, soft);
    if (kSpill >= 0) pUniform1f(kSpill, spill);
    if (kOpacity >= 0) pUniform1f(kOpacity, opacity);
    return true;
}

static void PictureCorners(ImVec2 a, ImVec2 b, float ox, float oy, float scale, float aspect, float rot, ImVec2 q[4]) {
    float pw = std::max(1.0f, b.x - a.x);
    float ph = std::max(1.0f, b.y - a.y);
    if (aspect < 0.05f) aspect = 1.0f;
    if (scale < 0.0f) scale = 0.0f;
    float cx = (a.x + b.x) * 0.5f + ox * pw * 0.5f;
    float cy = (a.y + b.y) * 0.5f + oy * ph * 0.5f;
    float hw = pw * 0.5f * scale * aspect;
    float hh = ph * 0.5f * scale;
    float rad = rot * 0.01745329252f;
    float cs = std::cos(rad);
    float sn = std::sin(rad);
    float xs[4] = {-hw, hw, hw, -hw};
    float ys[4] = {-hh, -hh, hh, hh};
    for (int i = 0; i < 4; i++) {
        q[i].x = cx + xs[i] * cs - ys[i] * sn;
        q[i].y = cy + xs[i] * sn + ys[i] * cs;
    }
}

static const char* MaskName(int kind) {
    static const char* names[] = {
        "Heart", "Circle", "Ring", "Star", "Spark", "Burst", "Mask", "Moon",
        "Sun", "Cat", "Dog", "Fox", "Rabbit", "Owl", "Bird", "Flight",
        "Fish", "Butterfly", "Snake", "Elephant", "Tiger", "Bull", "Deer", "Stag",
        "Tree", "Flower", "Leaf", "Peak", "Range", "Wave"
    };
    if (kind < 0 || kind >= (int)(sizeof(names) / sizeof(names[0]))) return "Mask";
    return names[kind];
}

static void MaskDefaults(ClipMask& m, int kind) {
    m = ClipMask();
    if (kind < 0 || kind >= MaskShapeCount()) kind = 0;
    m.kind = kind;
    m.size = 0.46f;
    m.aspect = 1.0f;
    m.feather = 0.02f;
    m.border = 0.18f;
    m.borderOp = 1.0f;
}

static void DrawMaskGuides(ImVec2 view0, ImVec2 view1) {
    if (!maskOpen || maskClip < 0 || maskClip >= (int)clips.size()) return;
    const Clip& c = clips[maskClip];
    if (c.masks.empty()) return;
    if (currentTime < c.startTime || currentTime >= c.startTime + c.duration) return;
    ImVec2 boxA, boxB;
    FitAspectBox(view0, view1, ClipPixelAspect(maskClip), boxA, boxB);
    float ox = c.gsX, oy = c.gsY, sc = c.gsScale, asp = c.gsAspect, rot = c.gsRot, cover = 1.0f;
    PoseClip(c, currentTime, ox, oy, sc, asp, rot, cover);
    if (pglUseProgram) pglUseProgram(0);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    ImGuiIO& io = ImGui::GetIO();
    glOrtho(0, io.DisplaySize.x, io.DisplaySize.y, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    int n = (int)c.masks.size();
    if (n > 4) n = 4;
    ImVec2 q[4];
    PictureCorners(boxA, boxB, ox, oy, sc, asp, rot, q);
    for (int mi = 0; mi < n; mi++) DrawShapeMark(q, c.masks[mi], 1.0f);
    if (pglUseProgram) pglUseProgram(0);
    glColor4f(1.f, 1.f, 1.f, 1.f);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glDisable(GL_BLEND);
}

static GLuint gFxKeep = 0;
static int gFxKeepW = 0;
static int gFxKeepH = 0;

static bool SaveViewTex(int rx, int gy, int rw, int rh) {
    if (rw < 2 || rh < 2) return false;
    if (!gFxKeep) glGenTextures(1, &gFxKeep);
    glBindTexture(GL_TEXTURE_2D, gFxKeep);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (gFxKeepW != rw || gFxKeepH != rh) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, rw, rh, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        gFxKeepW = rw;
        gFxKeepH = rh;
    }
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, rx, gy, rw, rh);
    return true;
}


static void RestoreViewOutside(int rx, int ry, int rw, int rh, int gy, int screenW, int screenH, const ImVec2 q[4], int maskClip = -1, ImVec2 view0 = ImVec2(0, 0), ImVec2 view1 = ImVec2(0, 0)) {
    if (!gFxKeep || rw < 2 || rh < 2) return;
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glEnable(GL_STENCIL_TEST);
    glStencilMask(0xFF);
    glClearStencil(0);
    glClear(GL_STENCIL_BUFFER_BIT);
    glStencilFunc(GL_ALWAYS, 1, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
    glDisable(GL_TEXTURE_2D);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0, screenW, screenH, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    bool masked = false;
    if (maskClip >= 0 && maskClip < (int)clips.size() && !clips[maskClip].masks.empty() && EnsureShapeMark()) {
        int n = (int)clips[maskClip].masks.size();
        if (n > 4) n = 4;
        for (int i = 0; i < n; i++) DrawShapeMark(q, clips[maskClip].masks[i], 0.0f);
        if (pglUseProgram) pglUseProgram(0);
        masked = true;
    }
    if (!masked) {
        glBegin(GL_QUADS);
        glVertex2f(q[0].x, q[0].y);
        glVertex2f(q[1].x, q[1].y);
        glVertex2f(q[2].x, q[2].y);
        glVertex2f(q[3].x, q[3].y);
        glEnd();
    }
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glStencilFunc(GL_EQUAL, 0, 0xFF);
    glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
    glEnable(GL_SCISSOR_TEST);
    glScissor(rx, gy, rw, rh);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, gFxKeep);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_REPLACE);
    glColor4f(1.f, 1.f, 1.f, 1.f);
    float x0 = (float)rx, y0 = (float)ry, x1 = (float)(rx + rw), y1 = (float)(ry + rh);
    glBegin(GL_QUADS);
    glTexCoord2f(0, 1); glVertex2f(x0, y0);
    glTexCoord2f(1, 1); glVertex2f(x1, y0);
    glTexCoord2f(1, 0); glVertex2f(x1, y1);
    glTexCoord2f(0, 0); glVertex2f(x0, y1);
    glEnd();
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_STENCIL_TEST);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
}

static void DrawObjectShadow(const ImVec2 q[4], float amount, float thickPx) {
    if (amount < 0.012f || thickPx < 0.4f) return;
    float cx = (q[0].x + q[1].x + q[2].x + q[3].x) * 0.25f;
    float cy = (q[0].y + q[1].y + q[2].y + q[3].y) * 0.25f;
    glDisable(GL_TEXTURE_2D);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    float drop = thickPx * 0.38f;
    const int layers = 8;
    for (int i = layers; i >= 1; --i) {
        float t = (float)i / (float)layers;
        float grow = thickPx * t;
        float a = amount * 0.20f * (1.0f - t * 0.75f);
        if (a < 0.004f) continue;
        glColor4f(0.0f, 0.0f, 0.0f, a);
        glBegin(GL_QUADS);
        for (int k = 0; k < 4; k++) {
            float dx = q[k].x - cx;
            float dy = q[k].y - cy;
            float len = std::sqrt(dx * dx + dy * dy);
            float s = len > 0.5f ? (len + grow) / len : 1.0f;
            glVertex2f(cx + dx * s, cy + dy * s + drop);
        }
        glEnd();
    }
    glEnable(GL_TEXTURE_2D);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
}

static bool centerGuideX = false;
static bool centerGuideY = false;
static ImVec2 centerGuide0(0, 0);
static ImVec2 centerGuide1(0, 0);
static int centerDragKind = 0;
static int centerDragId = -1;
static float centerRawX = 0.0f;
static float centerRawY = 0.0f;

static void CenterDragStop() {
    centerDragKind = 0;
    centerDragId = -1;
}

static void CenterGuideSet(bool onX, bool onY) {
    centerGuideX = onX;
    centerGuideY = onY;
    if (previewFrameValid) {
        centerGuide0 = previewFrameMin;
        centerGuide1 = previewFrameMax;
    }
}

static float CenterSnapZero(float raw, float span, bool& on) {
    float px = raw * span * 0.5f;
    if (std::fabs(px) <= 16.0f) { on = true; return 0.0f; }
    on = false;
    return raw;
}

static float CenterSnapHalf(float raw, float span, bool& on) {
    float px = (raw - 0.5f) * span;
    if (std::fabs(px) <= 16.0f) { on = true; return 0.5f; }
    on = false;
    return raw;
}

static void DrawCenterGuides() {
    bool drawX = centerGuideX;
    bool drawY = centerGuideY;
    centerGuideX = false;
    centerGuideY = false;
    if (!drawX && !drawY) return;
    float x0 = centerGuide0.x, y0 = centerGuide0.y, x1 = centerGuide1.x, y1 = centerGuide1.y;
    if (x1 - x0 < 2.0f || y1 - y0 < 2.0f) return;
    ImGuiIO& io = ImGui::GetIO();
    if (pglUseProgram) pglUseProgram(0);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_SCISSOR_TEST);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0, io.DisplaySize.x, io.DisplaySize.y, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glColor4f(0.45f, 0.86f, 1.0f, 0.90f);
    glLineWidth(1.0f);
    glBegin(GL_LINES);
    if (drawX) {
        float mx = (x0 + x1) * 0.5f;
        glVertex2f(mx, y0);
        glVertex2f(mx, y1);
    }
    if (drawY) {
        float my = (y0 + y1) * 0.5f;
        glVertex2f(x0, my);
        glVertex2f(x1, my);
    }
    glEnd();
    glLineWidth(1.0f);
    glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
    glDisable(GL_BLEND);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
}

#ifdef HAVE_FFMPEG
static float ShownAspect(int clip) {
    if (clip >= 0) {
        if (playingClip == clip && player && player->width > 0 && player->height > 0)
            return (float)player->width / (float)player->height;
        if (playingClipB == clip && playerB && playerB->width > 0 && playerB->height > 0)
            return (float)playerB->width / (float)playerB->height;
        if (playingClipUnder == clip && playerUnder && playerUnder->width > 0 && playerUnder->height > 0)
            return (float)playerUnder->width / (float)playerUnder->height;
    }
    if (clip >= 0 && clip < (int)clips.size()) {
        int mid = clips[clip].mediaId;
        if (mid >= 0 && mid < (int)media.size()) {
            if (media[mid].thumbW > 0 && media[mid].thumbH > 0)
                return (float)media[mid].thumbW / (float)media[mid].thumbH;
            if (media[mid].aspect > 0.01f) return media[mid].aspect;
        }
    }
    return 16.0f / 9.0f;
}

static float XformEffectScale(int clip, int top) {
    if (clip < 0 || fxOther < 0 || fxActiveId.empty() || top < 0) return 1.0f;
    int a = -1, b = -1;
    float prog = 0;
    std::string id;
    if (!TransitionForClip(top, currentTime, a, b, prog, id)) return 1.0f;
    FxLook look;
    FxEvaluate(id.c_str(), prog, look);
    if (clip == a) return look.scaleA;
    if (clip == b) return look.scaleB;
    return 1.0f;
}

static bool IsLiveGsClip(int clip) {
    if (clip < 0) return false;
    if (clip == gsDrawClip) return true;
    for (int s = 0; s < 5; s++) if (gsMoreDraw[s] == clip) return true;
    return false;
}

static bool XformOnScreen(int clip, int top, int plate) {
    if (clip < 0 || clip >= (int)clips.size()) return false;
    if (clip == top || clip == plate || IsLiveGsClip(clip) || clip == playingClip) return true;
    if (fxOther >= 0 && clip == playingClipB) return true;
    for (int i = 0; i < bgShowN; i++) if (bgShow[i] == clip) return true;
    return false;
}

struct XformGeom {
    ImVec2 q[4];
    ImVec2 box0, box1;
    ImVec2 center, top, right, rot;
    float hw = 0, hh = 0;
    bool ok = false;
};

static XformGeom MakeXformGeom(int clip, int top) {
    XformGeom g;
    if (!previewFrameValid || clip < 0 || clip >= (int)clips.size()) return g;
    if (IsLiveGsClip(clip)) {
        g.box0 = fitValid ? fitA : previewFrameMin;
        g.box1 = fitValid ? fitB : previewFrameMax;
    } else {
        FitAspectBox(previewFrameMin, previewFrameMax, ShownAspect(clip), g.box0, g.box1);
    }
    const Clip& c = clips[clip];
    PictureCorners(g.box0, g.box1, c.gsX, c.gsY, c.gsScale * XformEffectScale(clip, top), c.gsAspect, c.gsRot, g.q);
    g.center = ImVec2((g.q[0].x + g.q[2].x) * 0.5f, (g.q[0].y + g.q[2].y) * 0.5f);
    g.top = ImVec2((g.q[0].x + g.q[1].x) * 0.5f, (g.q[0].y + g.q[1].y) * 0.5f);
    g.right = ImVec2((g.q[1].x + g.q[2].x) * 0.5f, (g.q[1].y + g.q[2].y) * 0.5f);
    float dx = g.top.x - g.center.x;
    float dy = g.top.y - g.center.y;
    g.hh = std::sqrt(dx * dx + dy * dy);
    float len = g.hh < 1.0f ? 1.0f : g.hh;
    g.rot = ImVec2(g.top.x + dx / len * 18.0f, g.top.y + dy / len * 18.0f);
    float rx = g.right.x - g.center.x;
    float ry = g.right.y - g.center.y;
    g.hw = std::sqrt(rx * rx + ry * ry);
    g.ok = true;
    return g;
}

static int HitXform(int clip, int top, ImVec2 m) {
    XformGeom g = MakeXformGeom(clip, top);
    if (!g.ok) return 0;
    auto nearP = [&](ImVec2 p, float r) {
        float x = m.x - p.x, y = m.y - p.y;
        return x * x + y * y <= r * r;
    };
    if (nearP(g.rot, 14.0f)) return 3;
    if (nearP(g.q[2], 14.0f)) return 2;
    if (nearP(g.right, 12.0f)) return 4;
    float rad = clips[clip].gsRot * 0.01745329252f;
    float cs = std::cos(rad), sn = std::sin(rad);
    float dx = m.x - g.center.x, dy = m.y - g.center.y;
    float lx = dx * cs + dy * sn;
    float ly = -dx * sn + dy * cs;
    if (std::fabs(lx) <= g.hw + 4.0f && std::fabs(ly) <= g.hh + 4.0f) return 1;
    return 0;
}

static void DragXform(int clip, int top) {
    if (xformDrag == 0 || clip < 0 || clip >= (int)clips.size()) return;
    XformGeom g = MakeXformGeom(clip, top);
    if (!g.ok) return;
    Clip& c = clips[clip];
    ImGuiIO& pio = ImGui::GetIO();
    float pw = std::max(1.0f, g.box1.x - g.box0.x);
    float ph = std::max(1.0f, g.box1.y - g.box0.y);
    float rad = c.gsRot * 0.01745329252f;
    float cs = std::cos(rad), sn = std::sin(rad);
    if (xformDrag == 1) {
        if (centerDragKind != 1 || centerDragId != clip) {
            centerDragKind = 1;
            centerDragId = clip;
            centerRawX = c.gsX;
            centerRawY = c.gsY;
        }
        centerRawX += pio.MouseDelta.x / (pw * 0.5f);
        centerRawY += pio.MouseDelta.y / (ph * 0.5f);
        if (centerRawX < -2.0f) centerRawX = -2.0f;
        if (centerRawX > 2.0f) centerRawX = 2.0f;
        if (centerRawY < -2.0f) centerRawY = -2.0f;
        if (centerRawY > 2.0f) centerRawY = 2.0f;
        bool hitX = false, hitY = false;
        c.gsX = CenterSnapZero(centerRawX, pw, hitX);
        c.gsY = CenterSnapZero(centerRawY, ph, hitY);
        CenterGuideSet(hitX, hitY);
    } else if (xformDrag == 2) {
        c.gsScale += (pio.MouseDelta.x * (cs - sn) + pio.MouseDelta.y * (sn + cs)) / std::max(40.0f, pw * 0.25f);
        c.gsFit = 2;
    } else if (xformDrag == 3) {
        float a0 = std::atan2((pio.MousePos.y - pio.MouseDelta.y) - g.center.y, (pio.MousePos.x - pio.MouseDelta.x) - g.center.x);
        float a1 = std::atan2(pio.MousePos.y - g.center.y, pio.MousePos.x - g.center.x);
        c.gsRot += (a1 - a0) * 57.2957795f;
    } else if (xformDrag == 4) {
        float along = pio.MouseDelta.x * cs + pio.MouseDelta.y * sn;
        c.gsAspect += along / (pw * 0.5f * std::max(0.05f, c.gsScale));
        c.gsFit = 2;
    }
    if (c.gsX < -2.0f) c.gsX = -2.0f;
    if (c.gsX > 2.0f) c.gsX = 2.0f;
    if (c.gsY < -2.0f) c.gsY = -2.0f;
    if (c.gsY > 2.0f) c.gsY = 2.0f;
    if (c.gsScale < 0.05f) c.gsScale = 0.05f;
    if (c.gsScale > 4.0f) c.gsScale = 4.0f;
    if (c.gsAspect < 0.25f) c.gsAspect = 0.25f;
    if (c.gsAspect > 4.0f) c.gsAspect = 4.0f;
    while (c.gsRot > 180.0f) c.gsRot -= 360.0f;
    while (c.gsRot < -180.0f) c.gsRot += 360.0f;
}

static void DrawXformChrome(int top, int plate) {
    if (selectedTitle >= 0) return;
    if (!xformOpen || !XformOnScreen(xformClip, top, plate)) return;
    XformGeom g = MakeXformGeom(xformClip, top);
    if (!g.ok) return;
    ImGuiIO& io = ImGui::GetIO();
    float sx0 = std::max(0.0f, previewFrameMin.x);
    float sy0 = std::max(0.0f, previewFrameMin.y);
    float sx1 = std::min(io.DisplaySize.x, previewFrameMax.x);
    float sy1 = std::min(io.DisplaySize.y, previewFrameMax.y);
    if (sx1 - sx0 < 1.0f || sy1 - sy0 < 1.0f) return;
    if (pglUseProgram) pglUseProgram(0);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glEnable(GL_SCISSOR_TEST);
    glScissor((int)sx0, (int)(io.DisplaySize.y - sy1), std::max(1, (int)(sx1 - sx0)), std::max(1, (int)(sy1 - sy0)));
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0, io.DisplaySize.x, io.DisplaySize.y, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glLineWidth(1.5f);
    glColor3f(0.95f, 0.82f, 0.25f);
    glBegin(GL_LINE_LOOP);
    glVertex2f(g.q[0].x, g.q[0].y);
    glVertex2f(g.q[1].x, g.q[1].y);
    glVertex2f(g.q[2].x, g.q[2].y);
    glVertex2f(g.q[3].x, g.q[3].y);
    glEnd();
    glBegin(GL_LINES);
    glVertex2f(g.top.x, g.top.y);
    glVertex2f(g.rot.x, g.rot.y);
    glEnd();
    auto knob = [](ImVec2 p, float r) {
        glBegin(GL_QUADS);
        glVertex2f(p.x - r, p.y - r);
        glVertex2f(p.x + r, p.y - r);
        glVertex2f(p.x + r, p.y + r);
        glVertex2f(p.x - r, p.y + r);
        glEnd();
    };
    glColor3f(1.0f, 1.0f, 1.0f);
    knob(g.q[2], 5.0f);
    knob(g.right, 4.5f);
    glColor3f(0.35f, 0.82f, 1.0f);
    knob(g.rot, 5.0f);
    glLineWidth(1.0f);
    glColor3f(1.0f, 1.0f, 1.0f);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glDisable(GL_SCISSOR_TEST);
}
#endif

void BlitVideo(ImVec2 p0, ImVec2 p1, GLuint tex, int vw, int vh, ImVec2 clip0, ImVec2 clip1,
               float ox = 0.0f, float oy = 0.0f, float scale = 1.0f, float aspect = 1.0f, float rot = 0.0f, bool blendAlpha = false, float cover = 1.0f,
               float shade = 0.0f, float shadePx = 0.0f, const ClipMask* masks = nullptr, int maskN = 0) {
    if (!tex || vw <= 0 || vh <= 0) return;
    if (cover < 0.0f) cover = 0.0f;
    if (cover > 1.0f) cover = 1.0f;
    if (cover <= 0.001f) return;
    float areaW = p1.x - p0.x;
    float areaH = p1.y - p0.y;
    if (areaW < 4 || areaH < 4) return;
    float picAspect = (float)vw / (float)vh;
    float areaAspect = areaW / areaH;
    ImVec2 a = p0, b = p1;
    if (picAspect > areaAspect) {
        float h = areaW / picAspect;
        float off = (areaH - h) * 0.5f;
        a.y += off; b.y -= off;
    } else {
        float w = areaH * picAspect;
        float off = (areaW - w) * 0.5f;
        a.x += off; b.x -= off;
    }
    if (recordFit) { fitA = a; fitB = b; fitValid = true; }
    bool moved = std::fabs(ox) > 0.0005f || std::fabs(oy) > 0.0005f || std::fabs(scale - 1.0f) > 0.0005f
        || std::fabs(aspect - 1.0f) > 0.0005f || std::fabs(rot) > 0.05f;
    ImVec2 quad[4];
    if (moved) PictureCorners(a, b, ox, oy, scale, aspect, rot, quad);
    ImGuiIO& io = ImGui::GetIO();
    float sx0 = std::max(moved ? clip0.x : a.x, std::max(0.0f, clip0.x));
    float sy0 = std::max(moved ? clip0.y : a.y, std::max(0.0f, clip0.y));
    float sx1 = std::min(moved ? clip1.x : b.x, std::min(io.DisplaySize.x, clip1.x));
    float sy1 = std::min(moved ? clip1.y : b.y, std::min(io.DisplaySize.y, clip1.y));
    if (previewFrameValid) {
        sx0 = std::max(sx0, previewFrameMin.x);
        sy0 = std::max(sy0, previewFrameMin.y);
        sx1 = std::min(sx1, previewFrameMax.x);
        sy1 = std::min(sy1, previewFrameMax.y);
    }
    if (sx1 - sx0 < 1.0f || sy1 - sy0 < 1.0f) return;

    bool masked = masks && maskN > 0 && BindMask(masks, maskN, vw, vh, cover);
    bool graded = masked || (activeGrade && BindGrade(*activeGrade, vw, vh, cover));
    if (!graded && pglUseProgram) pglUseProgram(0);
    glDisable(GL_DEPTH_TEST);
    bool useBlend = blendAlpha || cover < 0.999f || masked;
    if (useBlend) {
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    } else {
        glDisable(GL_BLEND);
    }
    glEnable(GL_SCISSOR_TEST);
    glScissor((int)sx0, (int)(io.DisplaySize.y - sy1), std::max(1, (int)(sx1 - sx0)), std::max(1, (int)(sy1 - sy0)));
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex);
    if (!graded) glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glColor4f(1.f, 1.f, 1.f, cover);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0, io.DisplaySize.x, io.DisplaySize.y, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    if (shade > 0.012f && shadePx > 0.4f) {
        ImVec2 sq[4];
        if (moved) {
            sq[0] = quad[0]; sq[1] = quad[1]; sq[2] = quad[2]; sq[3] = quad[3];
        } else {
            sq[0] = ImVec2(a.x, a.y); sq[1] = ImVec2(b.x, a.y); sq[2] = ImVec2(b.x, b.y); sq[3] = ImVec2(a.x, b.y);
        }
        if (graded && pglUseProgram) pglUseProgram(0);
        DrawObjectShadow(sq, shade * cover, shadePx * (areaH / 1080.0f));
        glBindTexture(GL_TEXTURE_2D, tex);
        if (masked) BindMask(masks, maskN, vw, vh, cover);
        else if (activeGrade && BindGrade(*activeGrade, vw, vh, cover)) {}
        else if (pglUseProgram) pglUseProgram(0);
        if (useBlend) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        } else {
            glDisable(GL_BLEND);
        }
        glColor4f(1.f, 1.f, 1.f, cover);
    }
    glBegin(GL_QUADS);
    if (moved) {
        glTexCoord2f(0, 0); glVertex2f(quad[0].x, quad[0].y);
        glTexCoord2f(1, 0); glVertex2f(quad[1].x, quad[1].y);
        glTexCoord2f(1, 1); glVertex2f(quad[2].x, quad[2].y);
        glTexCoord2f(0, 1); glVertex2f(quad[3].x, quad[3].y);
    } else {
        glTexCoord2f(0, 0); glVertex2f(a.x, a.y);
        glTexCoord2f(1, 0); glVertex2f(b.x, a.y);
        glTexCoord2f(1, 1); glVertex2f(b.x, b.y);
        glTexCoord2f(0, 1); glVertex2f(a.x, b.y);
    }
    glEnd();
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glDisable(GL_TEXTURE_2D);
    glColor4f(1.f, 1.f, 1.f, 1.f);
    glDisable(GL_BLEND);
    glDisable(GL_SCISSOR_TEST);
    if (graded && pglUseProgram) pglUseProgram(0);
}

static GLuint gTransTexA = 0;
static GLuint gTransTexB = 0;
static std::vector<unsigned char> gPlateA, gPlateB;
static int gPlateAw = 0, gPlateAh = 0, gPlateBw = 0, gPlateBh = 0;

#ifdef _WIN32
static bool DecodePlateRgba(const unsigned char* bytes, int nbytes, std::vector<unsigned char>& px, int& w, int& h) {
    px.clear();
    w = 0;
    h = 0;
    if (!bytes || nbytes < 32) return false;
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ownCo = (co == S_OK);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)nbytes);
    if (!mem) {
        if (ownCo) CoUninitialize();
        return false;
    }
    void* locked = GlobalLock(mem);
    if (locked) memcpy(locked, bytes, (size_t)nbytes);
    GlobalUnlock(mem);
    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(mem, TRUE, &stream) != S_OK) {
        GlobalFree(mem);
        if (ownCo) CoUninitialize();
        return false;
    }
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    bool ok = false;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr)) hr = factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &decoder);
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = factory->CreateFormatConverter(&conv);
    if (SUCCEEDED(hr)) {
        bool bgra = false;
        hr = conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
        if (FAILED(hr)) {
            bgra = true;
            hr = conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom);
        }
        UINT pw = 0, ph = 0;
        if (SUCCEEDED(hr)) hr = conv->GetSize(&pw, &ph);
        if (SUCCEEDED(hr) && pw >= 2 && ph >= 2 && pw <= 4096 && ph <= 4096) {
            px.resize((size_t)pw * ph * 4);
            hr = conv->CopyPixels(nullptr, pw * 4, (UINT)px.size(), px.data());
            if (SUCCEEDED(hr)) {
                if (bgra) {
                    for (size_t i = 0; i + 3 < px.size(); i += 4) {
                        unsigned char tmp = px[i];
                        px[i] = px[i + 2];
                        px[i + 2] = tmp;
                    }
                }
                w = (int)pw;
                h = (int)ph;
                ok = true;
            }
        }
    }
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (factory) factory->Release();
    stream->Release();
    if (ownCo) CoUninitialize();
    if (!ok) px.clear();
    return ok;
}
#endif

static void UploadTransTex(GLuint& id, const unsigned char* rgba, int w, int h) {
    if (!rgba || w < 2 || h < 2) return;
    if (!id) glGenTextures(1, &id);
    GLint prev = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    GLint unpack = 4;
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    glPixelStorei(GL_UNPACK_ALIGNMENT, unpack);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev);
}

static void EnsureTransPlates() {
#ifdef _WIN32
    static int done = 0;
    if (done) return;
    done = 1;
    int na = 0, nb = 0;
    const unsigned char* ba = TransPlateA(&na);
    const unsigned char* bb = TransPlateB(&nb);
    std::vector<unsigned char> pa, pb;
    int wa = 0, ha = 0, wb = 0, hb = 0;
    if (!DecodePlateRgba(ba, na, pa, wa, ha)) return;
    if (!DecodePlateRgba(bb, nb, pb, wb, hb)) return;
    UploadTransTex(gTransTexA, pa.data(), wa, ha);
    UploadTransTex(gTransTexB, pb.data(), wb, hb);
    gPlateA.swap(pa);
    gPlateB.swap(pb);
    gPlateAw = wa;
    gPlateAh = ha;
    gPlateBw = wb;
    gPlateBh = hb;
#else
    (void)0;
#endif
}

static void DrawMotionFields(int& kind, int& dir, float& speed, int& fadeOut, float& zoom, float& spin, float& opacity, float& zoom0, int& fadeIn) {
    if (kind < 0 || kind >= kAnimCount) {
        ImGui::TextDisabled("Pick a motion");
        for (int i = 0; i < kAnimCount; i++) {
            if (ImGui::Selectable(AnimName(i))) {
                kind = i;
                AnimDefaults(i, dir, speed, fadeOut, zoom, spin, zoom0, fadeIn);
            }
        }
        return;
    }
    ImGui::TextUnformatted(AnimName(kind));
    if (kind == 15) {
        ImGui::SliderFloat("Frequency", &speed, 0.5f, 8.0f, "%.1f /s");
        if (speed < 0.5f) speed = 0.5f;
        if (speed > 8.0f) speed = 8.0f;
        ImGui::TextDisabled("Flashes per second.");
    } else if (kind == 16 || kind == 17 || kind == 18) {
        ImGui::SliderFloat("Speed", &speed, 0.35f, 2.5f, "%.2f");
        if (speed < 0.35f) speed = 0.35f;
        if (speed > 2.5f) speed = 2.5f;
    } else if (kind >= 19) {
        ImGui::SliderFloat("Speed", &speed, 0.35f, 2.5f, "%.2f");
        if (speed < 0.35f) speed = 0.35f;
        if (speed > 2.5f) speed = 2.5f;
    } else {
        ImGui::TextUnformatted("From");
        ImGui::RadioButton("Left", &dir, 0);
        ImGui::SameLine();
        ImGui::RadioButton("Right", &dir, 1);
        ImGui::SameLine();
        ImGui::RadioButton("Top", &dir, 2);
        ImGui::SameLine();
        ImGui::RadioButton("Bottom", &dir, 3);
        ImGui::SliderFloat("Speed", &speed, 0.35f, 2.5f, "%.2f");
        if (speed < 0.35f) speed = 0.35f;
        if (speed > 2.5f) speed = 2.5f;
    }
    bool out = fadeOut != 0;
    if (kind == 18) {
        bool inn = fadeIn != 0;
        if (ImGui::Checkbox("Fade in", &inn)) fadeIn = inn ? 1 : 0;
    }
    if (ImGui::Checkbox("Fade out", &out)) fadeOut = out ? 1 : 0;
    if (kind == 18) {
        ImGui::SliderFloat("Start size", &zoom0, 0.0f, 3.0f, "%.2f");
        if (zoom0 < 0.0f) zoom0 = 0.0f;
        if (zoom0 > 3.0f) zoom0 = 3.0f;
        ImGui::SliderFloat("End size", &zoom, 0.0f, 3.0f, "%.2f");
        if (zoom < 0.0f) zoom = 0.0f;
        if (zoom > 3.0f) zoom = 3.0f;
    } else if (kind >= 19) {
        ImGui::SliderFloat("Distance", &zoom, 0.2f, 2.5f, "%.2f");
        if (zoom < 0.2f) zoom = 0.2f;
        if (zoom > 2.5f) zoom = 2.5f;
    } else {
        ImGui::SliderFloat("Zoom", &zoom, 0.2f, 2.5f, "%.2f");
        if (zoom < 0.2f) zoom = 0.2f;
        if (zoom > 2.5f) zoom = 2.5f;
    }
    ImGui::SliderFloat("Spin", &spin, -360.0f, 360.0f, "%.0f");
    if (spin < -360.0f) spin = -360.0f;
    if (spin > 360.0f) spin = 360.0f;
    ImGui::SliderFloat("Opacity", &opacity, 0.0f, 1.0f, "%.2f");
    if (opacity < 0.0f) opacity = 0.0f;
    if (opacity > 1.0f) opacity = 1.0f;
    if (kind == 16) ImGui::TextDisabled("Grows from nothing to Zoom.");
    else if (kind == 17) ImGui::TextDisabled("Starts at Zoom and grows until it leaves the frame.");
    else if (kind == 18) ImGui::TextDisabled("From start size to end size. Speed is how fast it arrives.");
    else if (kind == 19) ImGui::TextDisabled("Each letter blinks in its own slow rhythm until it locks. Fade out is the ending.");
    else if (kind == 20) ImGui::TextDisabled("Each letter comes in from a different place and lands in the word.");
    else if (kind == 21) ImGui::TextDisabled("Letters appear in order, then the word can fade out.");
    else if (kind == 22) ImGui::TextDisabled("Letters rise into place, one after another.");
    else if (kind == 23) ImGui::TextDisabled("Each letter turns into place. Spin is how far it turns.");
    else if (kind == 24) ImGui::TextDisabled("Letters drop in from above, each from its own height.");
    else if (kind == 25) ImGui::TextDisabled("Letters slide out from the middle into the word.");
    else if (kind == 26) ImGui::TextDisabled("Each letter pops up past its size, then settles.");
    else if (kind == 27) ImGui::TextDisabled("A wave runs through the letters and then rests.");
    else if (kind == 28) ImGui::TextDisabled("Each letter flips open from a thin edge.");
    else if (kind == 29) ImGui::TextDisabled("Letters start in the wrong places and slide home.");
    else if (kind == 30) ImGui::TextDisabled("Letters come in from the left and the right, taking turns.");
    else ImGui::TextDisabled("Zoom is the size it keeps. Spin is the turn it keeps.");
    if (ImGui::Button("Clear motion")) kind = -1;
}

static void DrawAnimCard(ImDrawList* dl, ImVec2 p0, ImVec2 p1, int kind) {
    if (!dl) return;
    float w = p1.x - p0.x;
    float h = p1.y - p0.y;
    if (w < 4.0f || h < 4.0f) return;
    bool letters = kind >= 19;
    dl->AddRectFilled(p0, p1, letters ? IM_COL32(8, 26, 30, 255) : IM_COL32(12, 12, 16, 255), 2.0f);
    dl->AddRect(p0, p1, letters ? IM_COL32(78, 176, 184, 255) : IM_COL32(70, 74, 86, 255), 2.0f);
    float t = std::fmod((float)ImGui::GetTime(), 2.6f) / 2.6f;
    if (t < 0.0f) t += 1.0f;
    int dir = 0, fadeOut = 1, fadeIn = 1;
    float speed = 1.0f, zoom = 1.0f, spin = 0.0f, zoom0 = 0.0f;
    AnimDefaults(kind, dir, speed, fadeOut, zoom, spin, zoom0, fadeIn);
    int bars = letters ? 4 : 1;
    dl->PushClipRect(p0, p1, true);
    for (int b = 0; b < bars; b++) {
        float phase = t;
        if (letters) {
            phase = t + b * 0.14f;
            if (phase > 1.0f) phase -= 1.0f;
        }
        Motion m = MotionAt(kind, dir, speed, fadeOut, zoom, spin, phase * 2.6f, 2.6f, zoom0, fadeIn);
        float bw = (letters ? w * 0.11f : w * 0.34f) * m.scale;
        float bh = h * 0.42f * m.scale * m.aspect;
        float spread = letters ? (b - 1.5f) * w * 0.16f : 0.0f;
        float cx = (p0.x + p1.x) * 0.5f + spread + m.ox * w * 0.22f;
        float cy = (p0.y + p1.y) * 0.5f + m.oy * h * 0.28f;
        float rad = m.rot * 0.01745329252f;
        float cs = std::cos(rad), sn = std::sin(rad);
        float hx = bw * 0.5f, hy = bh * 0.5f;
        ImVec2 q[4];
        float xs[4] = {-hx, hx, hx, -hx};
        float ys[4] = {-hy, -hy, hy, hy};
        for (int i = 0; i < 4; i++) {
            q[i].x = cx + xs[i] * cs - ys[i] * sn;
            q[i].y = cy + xs[i] * sn + ys[i] * cs;
        }
        int al = (int)(m.alpha * 255.0f);
        if (al < 0) al = 0;
        if (al > 255) al = 255;
        ImU32 fill = letters ? IM_COL32(86, 214, 206, al) : IM_COL32(214, 176, 96, al);
        ImU32 rim = letters ? IM_COL32(214, 255, 248, al) : IM_COL32(255, 236, 196, al);
        dl->AddTriangleFilled(q[0], q[1], q[2], fill);
        dl->AddTriangleFilled(q[0], q[2], q[3], fill);
        dl->AddLine(q[0], q[1], rim, 1.4f);
        dl->AddLine(q[1], q[2], rim, 1.4f);
        dl->AddLine(q[2], q[3], rim, 1.4f);
        dl->AddLine(q[3], q[0], rim, 1.4f);
    }
    dl->PopClipRect();
}

static void DrawTitleCard(ImDrawList* dl, ImVec2 p0, ImVec2 p1, int kind) {
    if (!dl) return;
    if (kind >= 8 && kind < kTitleKinds) {
        const TitleRecipe& r = kTitleMore[kind - 8];
        int br = (int)(r.fr * 28.0f + 8.0f);
        int bgc = (int)(r.fg * 28.0f + 8.0f);
        int bb = (int)(r.fb * 32.0f + 10.0f);
        if (r.look == 7 || r.look == 8 || r.look == 9) { br = 14; bgc = 16; bb = 22; }
        dl->AddRectFilled(p0, p1, IM_COL32(br, bgc, bb, 255), 2.0f);
        dl->PushClipRect(p0, p1, true);
        float w = p1.x - p0.x;
        float h = p1.y - p0.y;
        ImFont* font = FaceFont(r.face);
        if (!font) font = ImGui::GetFont();
        float big = std::max(10.0f, h * 0.30f);
        ImVec2 ts = font->CalcTextSizeA(big, 100000.0f, 0.0f, r.text);
        if (ts.x > w * 0.86f && ts.x > 1.0f) big *= (w * 0.86f) / ts.x;
        ts = font->CalcTextSizeA(big, 100000.0f, 0.0f, r.text);
        float x = (p0.x + p1.x - ts.x) * 0.5f;
        float y = (p0.y + p1.y - big) * 0.5f;
        if (r.bar) {
            dl->AddRectFilled(ImVec2(p0.x, y - h * 0.08f), ImVec2(p1.x, y + big + h * 0.08f), IM_COL32(8, 10, 14, 210));
        }
        int cr = (int)UnitByte(r.fr);
        int cg = (int)UnitByte(r.fg);
        int cb = (int)UnitByte(r.fb);
        int er = (int)UnitByte(r.er);
        int eg = (int)UnitByte(r.eg);
        int eb = (int)UnitByte(r.eb);
        float mx0 = x - 6.0f;
        float my0 = y - 3.0f;
        float mx1 = x + ts.x + 6.0f;
        float my1 = y + big + 3.0f;
        ImU32 ink = IM_COL32(cr, cg, cb, 230);
        if (r.motif == 5 || r.motif == 10) {
            int a = r.motif == 5 ? 150 : 100;
            dl->AddRectFilled(ImVec2(mx0, my0), ImVec2(mx1, my1), IM_COL32(er, eg, eb, a), r.motif == 5 ? 5.0f : 0.0f);
            if (r.motif == 10) dl->AddRect(ImVec2(mx0, my0), ImVec2(mx1, my1), ink, 0.0f, 0, 1.0f);
        }
        if (r.look)
            dl->AddText(font, big, ImVec2(x + 3.0f, y + 3.0f), IM_COL32(er, eg, eb, 220), r.text);
        if (r.ghost)
            dl->AddText(font, big, ImVec2(x - 2.0f, y), IM_COL32(er, eg, eb, 200), r.text);
        dl->AddText(font, big, ImVec2(x + 1.0f, y + 1.0f), IM_COL32(0, 0, 0, 90), r.text);
        dl->AddText(font, big, ImVec2(x, y), IM_COL32(cr, cg, cb, 255), r.text);
        if (r.rule == 1 || r.rule == 3)
            dl->AddLine(ImVec2(p0.x + w * 0.12f, y + big + 2.0f), ImVec2(p1.x - w * 0.12f, y + big + 2.0f), IM_COL32(cr, cg, cb, 220), 1.0f);
        if (r.rule == 2 || r.rule == 3)
            dl->AddLine(ImVec2(p0.x + w * 0.12f, y - 3.0f), ImVec2(p1.x - w * 0.12f, y - 3.0f), IM_COL32(cr, cg, cb, 220), 1.0f);
        if (r.frame) {
            ImVec2 a(p0.x + 4.0f, p0.y + 4.0f);
            ImVec2 b(p1.x - 4.0f, p1.y - 4.0f);
            ImU32 lc = IM_COL32(cr, cg, cb, 210);
            if (r.frame == 2) dl->AddRect(a, b, lc, 0.0f, 0, 1.0f);
            else if (r.frame == 3) {
                float mid = (a.y + b.y) * 0.5f;
                dl->AddLine(ImVec2(a.x, mid - 6.0f), ImVec2(a.x, mid + 6.0f), lc, 1.2f);
                dl->AddLine(ImVec2(b.x, mid - 6.0f), ImVec2(b.x, mid + 6.0f), lc, 1.2f);
            } else {
                float arm = w * 0.16f;
                dl->AddLine(ImVec2(a.x, a.y), ImVec2(a.x + arm, a.y), lc, 1.2f);
                dl->AddLine(ImVec2(a.x, a.y), ImVec2(a.x, a.y + arm * 0.6f), lc, 1.2f);
                dl->AddLine(ImVec2(b.x, a.y), ImVec2(b.x - arm, a.y), lc, 1.2f);
                dl->AddLine(ImVec2(b.x, a.y), ImVec2(b.x, a.y + arm * 0.6f), lc, 1.2f);
                dl->AddLine(ImVec2(a.x, b.y), ImVec2(a.x + arm, b.y), lc, 1.2f);
                dl->AddLine(ImVec2(a.x, b.y), ImVec2(a.x, b.y - arm * 0.6f), lc, 1.2f);
                dl->AddLine(ImVec2(b.x, b.y), ImVec2(b.x - arm, b.y), lc, 1.2f);
                dl->AddLine(ImVec2(b.x, b.y), ImVec2(b.x, b.y - arm * 0.6f), lc, 1.2f);
            }
        }
        if (r.motif == 1) {
            dl->AddLine(ImVec2(mx0 - 3.0f, my0), ImVec2(mx0 - 3.0f, my1), ink, 1.2f);
            dl->AddLine(ImVec2(mx0 - 3.0f, my0), ImVec2(mx0 + 5.0f, my0), ink, 1.2f);
            dl->AddLine(ImVec2(mx0 - 3.0f, my1), ImVec2(mx0 + 5.0f, my1), ink, 1.2f);
            dl->AddLine(ImVec2(mx1 + 3.0f, my0), ImVec2(mx1 + 3.0f, my1), ink, 1.2f);
            dl->AddLine(ImVec2(mx1 - 5.0f, my0), ImVec2(mx1 + 3.0f, my0), ink, 1.2f);
            dl->AddLine(ImVec2(mx1 - 5.0f, my1), ImVec2(mx1 + 3.0f, my1), ink, 1.2f);
        } else if (r.motif == 2) {
            float dcx = (mx0 + mx1) * 0.5f;
            float dcy = my1 + 5.0f;
            dl->AddTriangleFilled(ImVec2(dcx, dcy - 4.0f), ImVec2(dcx + 4.0f, dcy), ImVec2(dcx, dcy + 4.0f), ink);
            dl->AddTriangleFilled(ImVec2(dcx, dcy - 4.0f), ImVec2(dcx, dcy + 4.0f), ImVec2(dcx - 4.0f, dcy), ink);
        } else if (r.motif == 3) {
            dl->AddLine(ImVec2(mx0, my1 + 2.0f), ImVec2(mx1, my1 + 2.0f), ink, 1.1f);
            dl->AddLine(ImVec2(mx0 + 8.0f, my1 + 5.0f), ImVec2(mx1 - 8.0f, my1 + 5.0f), ink, 1.0f);
        } else if (r.motif == 4) {
            float my = (my0 + my1) * 0.5f;
            for (int i = 1; i <= 3; i++) {
                dl->AddCircleFilled(ImVec2(mx0 - 4.0f * (float)i, my), 1.3f, ink);
                dl->AddCircleFilled(ImVec2(mx1 + 4.0f * (float)i, my), 1.3f, ink);
            }
        } else if (r.motif == 6) {
            for (int i = 0; i < 4; i++)
                dl->AddLine(ImVec2(mx0 - 10.0f + (float)i * 2.0f, my1), ImVec2(mx0 - 6.0f + (float)i * 2.0f, my0), ink, 1.1f);
        } else if (r.motif == 7) {
            dl->AddRectFilled(ImVec2(mx0 - 2.0f, my0), ImVec2(mx0 + 3.0f, my1), IM_COL32(er, eg, eb, 240));
        } else if (r.motif == 8) {
            float my = (my0 + my1) * 0.5f;
            dl->AddLine(ImVec2(mx0 - 8.0f, my - 4.0f), ImVec2(mx0 - 4.0f, my), ink, 1.3f);
            dl->AddLine(ImVec2(mx0 - 4.0f, my), ImVec2(mx0 - 8.0f, my + 4.0f), ink, 1.3f);
            dl->AddLine(ImVec2(mx0 - 4.0f, my - 4.0f), ImVec2(mx0, my), ink, 1.3f);
            dl->AddLine(ImVec2(mx0, my), ImVec2(mx0 - 4.0f, my + 4.0f), ink, 1.3f);
        } else if (r.motif == 9) {
            for (float dx = mx0; dx < mx1; dx += 8.0f)
                dl->AddLine(ImVec2(dx, my1 + 2.0f), ImVec2(dx + 4.0f < mx1 ? dx + 4.0f : mx1, my1 + 2.0f), ink, 1.1f);
        } else if (r.motif == 11) {
            float dcx = (mx0 + mx1) * 0.5f;
            for (int i = -2; i <= 2; i++) {
                if (i == 0) continue;
                float ox = dcx + (float)i * 7.0f;
                dl->AddLine(ImVec2(ox, my0 - 7.0f), ImVec2(ox, my0 - 1.0f), ink, 1.1f);
            }
        } else if (r.motif == 12) {
            dl->AddLine(ImVec2(mx0, my1 + 2.0f), ImVec2(mx1, my1 + 2.0f), ink, 1.1f);
            dl->AddLine(ImVec2(mx0, my1 - 1.0f), ImVec2(mx0, my1 + 5.0f), ink, 1.1f);
            dl->AddLine(ImVec2(mx1, my1 - 1.0f), ImVec2(mx1, my1 + 5.0f), ink, 1.1f);
        } else if (r.motif == 13) {
            float my = (my0 + my1) * 0.5f;
            dl->AddRectFilled(ImVec2(mx0 - 8.0f, my - 3.0f), ImVec2(mx0 - 2.0f, my + 3.0f), IM_COL32(er, eg, eb, 240));
        } else if (r.motif == 14) {
            dl->AddCircleFilled(ImVec2(mx0, my0), 1.6f, ink);
            dl->AddCircleFilled(ImVec2(mx1, my0), 1.6f, ink);
            dl->AddCircleFilled(ImVec2(mx0, my1), 1.6f, ink);
            dl->AddCircleFilled(ImVec2(mx1, my1), 1.6f, ink);
        } else if (r.motif == 15) {
            dl->AddLine(ImVec2(mx0 - 6.0f, my0), ImVec2(mx0 - 1.0f, my0), ink, 1.2f);
            dl->AddLine(ImVec2(mx0, my0 - 6.0f), ImVec2(mx0, my0 - 1.0f), ink, 1.2f);
            dl->AddLine(ImVec2(mx1 + 1.0f, my0), ImVec2(mx1 + 6.0f, my0), ink, 1.2f);
            dl->AddLine(ImVec2(mx1, my0 - 6.0f), ImVec2(mx1, my0 - 1.0f), ink, 1.2f);
            dl->AddLine(ImVec2(mx0 - 6.0f, my1), ImVec2(mx0 - 1.0f, my1), ink, 1.2f);
            dl->AddLine(ImVec2(mx0, my1 + 1.0f), ImVec2(mx0, my1 + 6.0f), ink, 1.2f);
            dl->AddLine(ImVec2(mx1 + 1.0f, my1), ImVec2(mx1 + 6.0f, my1), ink, 1.2f);
            dl->AddLine(ImVec2(mx1, my1 + 1.0f), ImVec2(mx1, my1 + 6.0f), ink, 1.2f);
        }
        dl->PopClipRect();
        dl->AddRect(p0, p1, IM_COL32(78, 82, 96, 255), 2.0f);
        return;
    }
    ImU32 bg = IM_COL32(16, 34, 26, 255);
    if (kind == 7 || kind == 3) bg = IM_COL32(16, 20, 46, 255);
    if (kind == 2 || kind == 6) bg = IM_COL32(10, 12, 16, 255);
    dl->AddRectFilled(p0, p1, bg, 2.0f);
    dl->PushClipRect(p0, p1, true);
    float w = p1.x - p0.x;
    float h = p1.y - p0.y;
    TitleCard sample;
    sample.kind = kind;
    TitleLook(sample);
    ImFont* font = FaceFont(sample.face);
    if (!font) font = ImGui::GetFont();
    ImFont* subFont = (sample.scriptLine && titleScript) ? titleScript : font;
    const char* main = "Title";
    const char* under = nullptr;
    float cx = (p0.x + p1.x) * 0.5f;
    float cy = (p0.y + p1.y) * 0.5f;
    float big = std::max(11.0f, h * 0.28f);
    float subPx = std::max(9.0f, h * 0.16f);
    bool bar = false;
    bool left = false;
    if (kind == 1) { main = "Headline"; cy = p0.y + h * 0.28f; }
    else if (kind == 2) { main = "Name"; under = "Role"; cy = p0.y + h * 0.72f; bar = true; }
    else if (kind == 3) { main = "Name"; under = "A film by"; cy = p0.y + h * 0.55f; }
    else if (kind == 4) { main = "Chapter"; left = true; cx = p0.x + w * 0.12f; }
    else if (kind == 5) { main = "Note"; left = true; cx = p0.x + w * 0.1f; cy = p0.y + h * 0.28f; big = subPx; }
    else if (kind == 6) { main = "Title"; under = "Line"; cy = p0.y + h * 0.74f; bar = true; }
    else if (kind == 7) { main = "The End"; big = std::max(12.0f, h * 0.30f); }
    if (bar) {
        float y0 = cy - h * 0.22f;
        float y1 = cy + h * 0.22f;
        dl->AddRectFilled(ImVec2(p0.x, y0), ImVec2(p1.x, y1), IM_COL32(20, 24, 32, 230));
    }
    auto textAt = [&](const char* s, ImFont* fnt, float size, float y, const float col[3]) {
        if (!s || !fnt) return;
        ImVec2 ts = fnt->CalcTextSizeA(size, 100000.0f, 0.0f, s);
        float x = left ? cx : cx - ts.x * 0.5f;
        dl->AddText(fnt, size, ImVec2(x + 1.0f, y + 1.0f), IM_COL32(0, 0, 0, 110), s);
        int r = (int)UnitByte(col[0]);
        int g = (int)UnitByte(col[1]);
        int b = (int)UnitByte(col[2]);
        dl->AddText(fnt, size, ImVec2(x, y), IM_COL32(r, g, b, 255), s);
    };
    if (kind == 3 && under) textAt(under, subFont, subPx, cy - subPx * 1.3f, sample.fill);
    textAt(main, font, big, cy - big * 0.5f, sample.fill);
    if (kind != 3 && under) textAt(under, subFont, subPx, cy + big * 0.45f, sample.fill);
    dl->PopClipRect();
    dl->AddRect(p0, p1, IM_COL32(78, 82, 96, 255), 2.0f);
}

static void DrawTransitionCard(ImDrawList* dl, ImVec2 p0, ImVec2 p1, const char* id) {
    if (!dl || !id) return;
    float span = 3.0f;
    float shown = std::fmod((float)ImGui::GetTime(), span * 2.0f);
    if (shown < 0.0f) shown += span * 2.0f;
    if (shown > span) shown = span * 2.0f - shown;
    float progress = shown / span;
    FxLook look;
    FxEvaluate(id, progress, look);
    if (look.shape != 0 && !gPlateA.empty() && !gPlateB.empty()) {
        const int tw = 192, th = 108;
        static std::vector<unsigned char> pix;
        pix.resize((size_t)tw * (size_t)th * 4);
        FxPaint(look, pix.data(), tw, th, gPlateA.data(), gPlateAw, gPlateAh, gPlateB.data(), gPlateBw, gPlateBh);
        struct Slot { const char* id; GLuint tex; };
        static Slot slots[64];
        GLuint tex = 0;
        for (int i = 0; i < 64; i++) {
            if (slots[i].id == id) { tex = slots[i].tex; break; }
            if (!slots[i].id) {
                slots[i].id = id;
                glGenTextures(1, &slots[i].tex);
                tex = slots[i].tex;
                break;
            }
        }
        if (tex) {
            GLint prev = 0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev);
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, tw, th, 0, GL_RGBA, GL_UNSIGNED_BYTE, pix.data());
            glBindTexture(GL_TEXTURE_2D, (GLuint)prev);
            dl->PushClipRect(p0, p1, true);
            dl->AddImage((ImTextureID)(intptr_t)tex, p0, p1, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE);
            dl->AddRect(p0, p1, IM_COL32(90, 96, 110, 255), 2.0f);
            dl->PopClipRect();
            return;
        }
    }
    float wb = look.alphaB;
    if (wb < 0.0f) wb = 0.0f;
    if (wb > 1.0f) wb = 1.0f;
    dl->PushClipRect(p0, p1, true);
    if (gTransTexA && gTransTexB) {
        auto zoomUv = [](float scale, ImVec2& u0, ImVec2& u1) {
            if (scale < 1.0f) scale = 1.0f;
            float half = 0.5f / scale;
            u0 = ImVec2(0.5f - half, 0.5f - half);
            u1 = ImVec2(0.5f + half, 0.5f + half);
        };
        ImVec2 ua0, ua1, ub0, ub1;
        zoomUv(look.scaleA, ua0, ua1);
        zoomUv(look.scaleB, ub0, ub1);
        ImTextureID texA = (ImTextureID)(intptr_t)gTransTexA;
        ImTextureID texB = (ImTextureID)(intptr_t)gTransTexB;
        dl->AddImage(texA, p0, p1, ua0, ua1, IM_COL32_WHITE);
        if (look.wipe == 0) {
            int ba = (int)(wb * 255.0f);
            if (ba > 0) dl->AddImage(texB, p0, p1, ub0, ub1, IM_COL32(255, 255, 255, ba));
        } else if (wb > 0.001f) {
            ImVec2 c0 = p0, c1 = p1;
            if (look.wipe == 1) c1.x = p0.x + (p1.x - p0.x) * wb;
            else if (look.wipe == 2) c0.x = p1.x - (p1.x - p0.x) * wb;
            else if (look.wipe == 3) c1.y = p0.y + (p1.y - p0.y) * wb;
            else c0.y = p1.y - (p1.y - p0.y) * wb;
            if (c1.x - c0.x >= 1.0f && c1.y - c0.y >= 1.0f) {
                dl->PushClipRect(c0, c1, true);
                dl->AddImage(texB, p0, p1, ub0, ub1, IM_COL32_WHITE);
                dl->PopClipRect();
            }
        }
    } else {
        dl->AddRectFilled(p0, p1, IM_COL32(18, 20, 26, 255), 2.0f);
        auto box = [&](float sc, ImVec2& a, ImVec2& b) {
            float cx = (p0.x + p1.x) * 0.5f;
            float cy = (p0.y + p1.y) * 0.5f;
            float hw = (p1.x - p0.x) * 0.5f * sc;
            float hh = (p1.y - p0.y) * 0.5f * sc;
            a = ImVec2(cx - hw, cy - hh);
            b = ImVec2(cx + hw, cy + hh);
        };
        ImVec2 a0, a1, b0, b1;
        box(look.scaleA, a0, a1);
        box(look.scaleB, b0, b1);
        if (look.wipe == 0) {
            int aa = (int)((1.0f - wb) * 255.0f);
            if (aa < 0) aa = 0;
            if (aa > 255) aa = 255;
            dl->AddRectFilled(a0, a1, IM_COL32(196, 122, 64, aa));
            int ba = (int)(wb * 255.0f);
            if (ba > 0) dl->AddRectFilled(b0, b1, IM_COL32(70, 148, 214, ba));
        } else {
            dl->AddRectFilled(a0, a1, IM_COL32(196, 122, 64, 255));
            ImVec2 c0 = p0, c1 = p1;
            if (look.wipe == 1) c1.x = p0.x + (p1.x - p0.x) * wb;
            else if (look.wipe == 2) c0.x = p1.x - (p1.x - p0.x) * wb;
            else if (look.wipe == 3) c1.y = p0.y + (p1.y - p0.y) * wb;
            else c0.y = p1.y - (p1.y - p0.y) * wb;
            dl->PushClipRect(c0, c1, true);
            dl->AddRectFilled(b0, b1, IM_COL32(70, 148, 214, 255));
            dl->PopClipRect();
        }
    }
    if (look.dip > 0.001f) {
        float k = look.dip > 1.0f ? 1.0f : look.dip;
        int a = (int)(k * 255.0f);
        int r = (int)(look.dipR * 255.0f);
        int g = (int)(look.dipG * 255.0f);
        int b = (int)(look.dipB * 255.0f);
        dl->AddRectFilled(p0, p1, IM_COL32(r, g, b, a));
    }
    dl->AddRect(p0, p1, IM_COL32(90, 96, 110, 255), 2.0f);
    dl->PopClipRect();
}

static bool DrawShapePreview(ImVec2 p0, ImVec2 p1, GLuint texA, int aw, int ah, GLuint texB, int bw, int bh, const FxLook& look) {
    if (look.shape == 0 || !texA || !texB || aw < 1 || ah < 1 || bw < 1 || bh < 1) return false;
    if ((long long)aw * ah > 3840LL * 2160LL || (long long)bw * bh > 3840LL * 2160LL) return false;
    static std::vector<unsigned char> pixA, pixB, out;
    pixA.resize((size_t)aw * (size_t)ah * 4);
    pixB.resize((size_t)bw * (size_t)bh * 4);
    GLint prevTex = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    GLint pack = 4, unpack = 4;
    glGetIntegerv(GL_PACK_ALIGNMENT, &pack);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &unpack);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    for (int n = 0; n < 8 && glGetError() != GL_NO_ERROR; n++) {}
    glBindTexture(GL_TEXTURE_2D, texA);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixA.data());
    glBindTexture(GL_TEXTURE_2D, texB);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixB.data());
    bool readOk = glGetError() == GL_NO_ERROR;
    glPixelStorei(GL_PACK_ALIGNMENT, pack);
    if (!readOk) {
        glPixelStorei(GL_UNPACK_ALIGNMENT, unpack);
        glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex);
        return false;
    }
    int dw = aw;
    int dh = ah;
    if (dw > 960) {
        dh = (int)((double)ah * 960.0 / (double)aw + 0.5);
        dw = 960;
    }
    if (dw < 2) dw = 2;
    if (dh < 2) dh = 2;
    dw &= ~1;
    dh &= ~1;
    if (dw < 2) dw = 2;
    if (dh < 2) dh = 2;
    out.resize((size_t)dw * (size_t)dh * 4);
    FxPaint(look, out.data(), dw, dh, pixA.data(), aw, ah, pixB.data(), bw, bh);
    static GLuint mixTex = 0;
    static int mixW = 0, mixH = 0;
    if (!mixTex) glGenTextures(1, &mixTex);
    glBindTexture(GL_TEXTURE_2D, mixTex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    if (mixW != dw || mixH != dh) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, dw, dh, 0, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
        mixW = dw;
        mixH = dh;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, dw, dh, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT, unpack);
    ImGuiIO& io = ImGui::GetIO();
    float areaW = p1.x - p0.x;
    float areaH = p1.y - p0.y;
    if (areaW < 4.0f || areaH < 4.0f) {
        glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex);
        return true;
    }
    ImVec2 box0 = p0, box1 = p1;
    float aspect = (float)dw / (float)dh;
    float areaAspect = areaW / areaH;
    if (aspect > areaAspect) {
        float hh = areaW / aspect;
        float off = (areaH - hh) * 0.5f;
        box0.y += off;
        box1.y -= off;
    } else {
        float ww = areaH * aspect;
        float off = (areaW - ww) * 0.5f;
        box0.x += off;
        box1.x -= off;
    }
    if (recordFit) { fitA = box0; fitB = box1; fitValid = true; }
    float sx0 = std::max(p0.x, 0.0f);
    float sy0 = std::max(p0.y, 0.0f);
    float sx1 = std::min(p1.x, io.DisplaySize.x);
    float sy1 = std::min(p1.y, io.DisplaySize.y);
    if (previewFrameValid) {
        sx0 = std::max(sx0, previewFrameMin.x);
        sy0 = std::max(sy0, previewFrameMin.y);
        sx1 = std::min(sx1, previewFrameMax.x);
        sy1 = std::min(sy1, previewFrameMax.y);
    }
    if (pglUseProgram) pglUseProgram(0);
    GLboolean blendOn = glIsEnabled(GL_BLEND);
    GLboolean scissorOn = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean texOn = glIsEnabled(GL_TEXTURE_2D);
    GLboolean depthOn = glIsEnabled(GL_DEPTH_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_BLEND);
    glEnable(GL_TEXTURE_2D);
    if (sx1 - sx0 >= 1.0f && sy1 - sy0 >= 1.0f) {
        glEnable(GL_SCISSOR_TEST);
        glScissor((int)sx0, (int)(io.DisplaySize.y - sy1), std::max(1, (int)(sx1 - sx0)), std::max(1, (int)(sy1 - sy0)));
        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadIdentity();
        glOrtho(0, io.DisplaySize.x, io.DisplaySize.y, 0, -1, 1);
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadIdentity();
        glBindTexture(GL_TEXTURE_2D, mixTex);
        glColor4f(1.f, 1.f, 1.f, 1.f);
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0); glVertex2f(box0.x, box0.y);
        glTexCoord2f(1, 0); glVertex2f(box1.x, box0.y);
        glTexCoord2f(1, 1); glVertex2f(box1.x, box1.y);
        glTexCoord2f(0, 1); glVertex2f(box0.x, box1.y);
        glEnd();
        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
        glMatrixMode(GL_MODELVIEW);
    }
    if (blendOn) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (scissorOn) glEnable(GL_SCISSOR_TEST); else glDisable(GL_SCISSOR_TEST);
    if (texOn) glEnable(GL_TEXTURE_2D); else glDisable(GL_TEXTURE_2D);
    if (depthOn) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    glColor4f(1.f, 1.f, 1.f, 1.f);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex);
    if (pglUseProgram) pglUseProgram(0);
    return true;
}

void BlitFxPair(ImVec2 p0, ImVec2 p1, GLuint texA, int aw, int ah, GLuint texB, int bw, int bh, const FxLook& look, const Clip* ca = nullptr, const Clip* cb = nullptr) {
    if (look.shape != 0 && DrawShapePreview(p0, p1, texA, aw, ah, texB, bw, bh, look)) return;
    if (!texA || aw <= 0 || ah <= 0) return;
    ImGuiIO& io = ImGui::GetIO();
    float areaW = p1.x - p0.x;
    float areaH = p1.y - p0.y;
    if (areaW < 4 || areaH < 4) return;
    auto letterbox = [&](int tw, int th, ImVec2& a, ImVec2& b) {
        a = p0;
        b = p1;
        if (tw <= 0 || th <= 0) return;
        float aspect = (float)tw / (float)th;
        float areaAspect = areaW / areaH;
        if (aspect > areaAspect) {
            float h = areaW / aspect;
            float off = (areaH - h) * 0.5f;
            a.y += off; b.y -= off;
        } else {
            float w = areaH * aspect;
            float off = (areaW - w) * 0.5f;
            a.x += off; b.x -= off;
        }
    };
    ImVec2 boxA0, boxA1, boxB0, boxB1;
    letterbox(aw, ah, boxA0, boxA1);
    bool haveB = texB && bw > 0 && bh > 0 && look.alphaB > 0.001f;
    if (haveB) letterbox(bw, bh, boxB0, boxB1);
    if (recordFit) { fitA = boxA0; fitB = boxA1; fitValid = true; }
    float sx0 = std::max(p0.x, 0.0f);
    float sy0 = std::max(p0.y, 0.0f);
    float sx1 = std::min(p1.x, io.DisplaySize.x);
    float sy1 = std::min(p1.y, io.DisplaySize.y);
    if (previewFrameValid) {
        sx0 = std::max(sx0, previewFrameMin.x);
        sy0 = std::max(sy0, previewFrameMin.y);
        sx1 = std::min(sx1, previewFrameMax.x);
        sy1 = std::min(sy1, previewFrameMax.y);
    }
    if (sx1 - sx0 < 1.0f || sy1 - sy0 < 1.0f) return;
    auto quad = [&](GLuint tex, int tw, int th, ImVec2 a, ImVec2 b, float alpha, float effectScale, const Clip* clip) {
        float sc = effectScale * (clip ? clip->gsScale : 1.0f);
        float asp = clip ? clip->gsAspect : 1.0f;
        float ox = clip ? clip->gsX : 0.0f;
        float oy = clip ? clip->gsY : 0.0f;
        float rot = clip ? clip->gsRot : 0.0f;
        if (clip) PoseClip(*clip, currentTime, ox, oy, sc, asp, rot, alpha);
        ImVec2 q[4];
        PictureCorners(a, b, ox, oy, sc, asp, rot, q);
        if (clip && clip->gsShade > 0.012f && clip->gsShadeSize > 0.4f) {
            if (pglUseProgram) pglUseProgram(0);
            DrawObjectShadow(q, clip->gsShade * alpha, clip->gsShadeSize * ((b.y - a.y) / 1080.0f));
            glBindTexture(GL_TEXTURE_2D, tex);
        }
        bool graded = activeGrade && BindGrade(*activeGrade, tw, th, alpha);
        if (!graded && pglUseProgram) pglUseProgram(0);
        glBindTexture(GL_TEXTURE_2D, tex);
        glColor4f(1.f, 1.f, 1.f, alpha);
        glBegin(GL_QUADS);
        glTexCoord2f(0, 0); glVertex2f(q[0].x, q[0].y);
        glTexCoord2f(1, 0); glVertex2f(q[1].x, q[1].y);
        glTexCoord2f(1, 1); glVertex2f(q[2].x, q[2].y);
        glTexCoord2f(0, 1); glVertex2f(q[3].x, q[3].y);
        glEnd();
        if (graded && pglUseProgram) pglUseProgram(0);
    };
    if (pglUseProgram) pglUseProgram(0);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_SCISSOR_TEST);
    glScissor((int)sx0, (int)(io.DisplaySize.y - sy1), std::max(1, (int)(sx1 - sx0)), std::max(1, (int)(sy1 - sy0)));
    glEnable(GL_TEXTURE_2D);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0, io.DisplaySize.x, io.DisplaySize.y, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glDisable(GL_BLEND);
    bool revealed = false;
    if (haveB && look.wipe == 0 && bgShowN > 0 && previewFrameValid) {
        static int stencilBits = -1;
        if (stencilBits < 0) {
            stencilBits = 0;
            glGetIntegerv(GL_STENCIL_BITS, &stencilBits);
        }
        int fbW = (int)io.DisplaySize.x;
        int fbH = (int)io.DisplaySize.y;
        int cx = (int)std::floor(std::max(0.0f, previewFrameMin.x));
        int top = (int)std::floor(std::max(0.0f, previewFrameMin.y));
        int right = (int)std::ceil(std::min((float)fbW, previewFrameMax.x));
        int bot = (int)std::ceil(std::min((float)fbH, previewFrameMax.y));
        int cy = fbH - bot;
        int cw = right - cx;
        int ch = bot - top;
        static GLuint revealTex = 0;
        static int revealW = 0, revealH = 0;
        if (stencilBits > 0 && cw > 1 && ch > 1 && cy >= 0 && cx + cw <= fbW && cy + ch <= fbH) {
            if (!revealTex) glGenTextures(1, &revealTex);
            glBindTexture(GL_TEXTURE_2D, revealTex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            if (revealW != cw || revealH != ch) {
                glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, cw, ch, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
                revealW = cw;
                revealH = ch;
            }
            for (int n = 0; n < 8 && glGetError() != GL_NO_ERROR; n++) {}
            glReadBuffer(GL_BACK);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, cx, cy, cw, ch);
            if (glGetError() == GL_NO_ERROR) revealed = true;
        }
        if (revealed) {
            float wa = 1.0f - look.alphaB;
            if (wa < 0.0f) wa = 0.0f;
            if (wa > 1.0f) wa = 1.0f;
            if (wa > 0.001f) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                quad(texA, aw, ah, boxA0, boxA1, wa, look.scaleA, ca);
            }
            glEnable(GL_STENCIL_TEST);
            glStencilMask(0xFF);
            glClearStencil(0);
            glClear(GL_STENCIL_BUFFER_BIT);
            glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
            glStencilFunc(GL_ALWAYS, 1, 0xFF);
            glStencilOp(GL_REPLACE, GL_REPLACE, GL_REPLACE);
            if (pglUseProgram) pglUseProgram(0);
            glDisable(GL_TEXTURE_2D);
            glDisable(GL_BLEND);
            float sc = look.scaleB * (cb ? cb->gsScale : 1.0f);
            float asp = cb ? cb->gsAspect : 1.0f;
            float ox = cb ? cb->gsX : 0.0f;
            float oy = cb ? cb->gsY : 0.0f;
            float rot = cb ? cb->gsRot : 0.0f;
            float maskCover = 1.0f;
            if (cb) PoseClip(*cb, currentTime, ox, oy, sc, asp, rot, maskCover);
            ImVec2 bq[4];
            PictureCorners(boxB0, boxB1, ox, oy, sc, asp, rot, bq);
            glColor4f(1.f, 1.f, 1.f, 1.f);
            glBegin(GL_QUADS);
            glVertex2f(bq[0].x, bq[0].y);
            glVertex2f(bq[1].x, bq[1].y);
            glVertex2f(bq[2].x, bq[2].y);
            glVertex2f(bq[3].x, bq[3].y);
            glEnd();
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glStencilFunc(GL_EQUAL, 1, 0xFF);
            glStencilOp(GL_KEEP, GL_KEEP, GL_KEEP);
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, revealTex);
            if (pglUseProgram) pglUseProgram(0);
            glDisable(GL_BLEND);
            float rx0 = (float)cx;
            float rx1 = (float)(cx + cw);
            float ryTop = (float)(fbH - (cy + ch));
            float ryBot = (float)(fbH - cy);
            glColor4f(1.f, 1.f, 1.f, 1.f);
            glBegin(GL_QUADS);
            glTexCoord2f(0, 1); glVertex2f(rx0, ryTop);
            glTexCoord2f(1, 1); glVertex2f(rx1, ryTop);
            glTexCoord2f(1, 0); glVertex2f(rx1, ryBot);
            glTexCoord2f(0, 0); glVertex2f(rx0, ryBot);
            glEnd();
            glDisable(GL_BLEND);
            quad(texA, aw, ah, boxA0, boxA1, 1.0f, look.scaleA, ca);
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            quad(texB, bw, bh, boxB0, boxB1, look.alphaB, look.scaleB, cb);
            glDisable(GL_STENCIL_TEST);
            glStencilMask(0xFF);
        }
    }
    if (!revealed) {
        quad(texA, aw, ah, boxA0, boxA1, 1.0f, look.scaleA, ca);
        if (haveB) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            if (look.wipe != 0) {
                float edge = look.alphaB;
                if (edge < 0) edge = 0;
                if (edge > 1) edge = 1;
                float x0 = sx0, y0 = sy0, x1 = sx1, y1 = sy1;
                float spanX = p1.x - p0.x;
                float spanY = p1.y - p0.y;
                if (look.wipe == 1) x1 = p0.x + spanX * edge;
                else if (look.wipe == 2) x0 = p1.x - spanX * edge;
                else if (look.wipe == 3) y1 = p0.y + spanY * edge;
                else if (look.wipe == 4) y0 = p1.y - spanY * edge;
                x0 = std::max(x0, sx0);
                y0 = std::max(y0, sy0);
                x1 = std::min(x1, sx1);
                y1 = std::min(y1, sy1);
                if (x1 - x0 >= 1.0f && y1 - y0 >= 1.0f) {
                    glScissor((int)x0, (int)(io.DisplaySize.y - y1), std::max(1, (int)(x1 - x0)), std::max(1, (int)(y1 - y0)));
                    quad(texB, bw, bh, boxB0, boxB1, 1.0f, look.scaleB, cb);
                }
            } else {
                quad(texB, bw, bh, boxB0, boxB1, look.alphaB, look.scaleB, cb);
            }
        }
    }
    if (look.dip > 0.001f) {
        float k = look.dip > 1.0f ? 1.0f : look.dip;
        if (pglUseProgram) pglUseProgram(0);
        glDisable(GL_TEXTURE_2D);
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glScissor((int)sx0, (int)(io.DisplaySize.y - sy1), std::max(1, (int)(sx1 - sx0)), std::max(1, (int)(sy1 - sy0)));
        glColor4f(look.dipR, look.dipG, look.dipB, k);
        glBegin(GL_QUADS);
        glVertex2f(sx0, sy0);
        glVertex2f(sx1, sy0);
        glVertex2f(sx1, sy1);
        glVertex2f(sx0, sy1);
        glEnd();
        glColor4f(1.f, 1.f, 1.f, 1.f);
    }
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glDisable(GL_STENCIL_TEST);
    glColor3f(1.f, 1.f, 1.f);
    glDisable(GL_BLEND);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_SCISSOR_TEST);
}

static void DrawBackgroundClip(int clip, ImVec2 view0, ImVec2 view1) {
    if (clip < 0 || clip >= (int)clips.size()) return;
    GLuint tex = 0;
    int tw = 0, th = 0;
#ifdef HAVE_FFMPEG
    auto take = [&](VideoPlayer* p, int id) -> bool {
        if (id == clip && p && p->hasFrame && p->texture && p->width > 0 && p->height > 0) {
            tex = p->texture;
            tw = p->width;
            th = p->height;
            return true;
        }
        return false;
    };
    if (!take(playerUnder, playingClipUnder) && !take(playerB, playingClipB) && !take(player, playingClip)) {
        int mid = clips[clip].mediaId;
        if (mid >= 0 && mid < (int)media.size() && media[mid].thumb) {
            tex = media[mid].thumb;
            tw = media[mid].thumbW;
            th = media[mid].thumbH;
        }
    }
#else
    int mid = clips[clip].mediaId;
    if (mid >= 0 && mid < (int)media.size() && media[mid].thumb) {
        tex = media[mid].thumb;
        tw = media[mid].thumbW;
        th = media[mid].thumbH;
    }
#endif
    if (!tex || tw < 1 || th < 1) return;
    const Clip& c = clips[clip];
    BusSegment grade = ClipGradeOf(c);
    if (const BusSegment* bs = BusAt(currentTime)) AddGrade(grade, *bs);
    static BusSegment layerGrade;
    layerGrade = grade;
    const BusSegment* saved = activeGrade;
    activeGrade = BusActive(layerGrade) ? &layerGrade : nullptr;
    bool rec = recordFit;
    recordFit = false;
    bool alpha = false;
    int mid = c.mediaId;
    if (mid >= 0 && mid < (int)media.size()) alpha = SolidHasAlpha(media[mid].path) || ClipUsesPngAlpha(c);
    float cover = OpacityAt(c, currentTime - c.startTime);
    float ox = c.gsX, oy = c.gsY, sc = c.gsScale, asp = c.gsAspect, rot = c.gsRot;
    PoseClip(c, currentTime, ox, oy, sc, asp, rot, cover);
    BlitVideo(view0, view1, tex, tw, th, view0, view1, ox, oy, sc, asp, rot, alpha || !c.masks.empty(), cover, c.gsShade, c.gsShadeSize,
              c.masks.empty() ? nullptr : c.masks.data(), (int)c.masks.size());
    recordFit = rec;
    activeGrade = saved;
}

void BlitKeyed(ImVec2 a, ImVec2 b, GLuint tex, float sim, float soft, float spill, float ox, float oy, float scale, float opacity, float aspect, float rot,
               float shade = 0.0f, float shadePx = 0.0f) {
    if (!tex || b.x - a.x < 2 || b.y - a.y < 2 || scale <= 0.0f) return;
    ImVec2 q[4];
    PictureCorners(a, b, ox, oy, scale, aspect, rot, q);
    if (shade > 0.012f && shadePx > 0.4f && pglUseProgram) pglUseProgram(0);
    if (shade > 0.012f && shadePx > 0.4f) {
        ImGuiIO& io = ImGui::GetIO();
        glMatrixMode(GL_PROJECTION);
        glPushMatrix();
        glLoadIdentity();
        glOrtho(0, io.DisplaySize.x, io.DisplaySize.y, 0, -1, 1);
        glMatrixMode(GL_MODELVIEW);
        glPushMatrix();
        glLoadIdentity();
        DrawObjectShadow(q, shade * opacity, shadePx * ((b.y - a.y) / 1080.0f));
        glPopMatrix();
        glMatrixMode(GL_PROJECTION);
        glPopMatrix();
        glMatrixMode(GL_MODELVIEW);
    }
    bool keyed = BindKey(sim, soft, spill, opacity);
    if (!keyed && pglUseProgram) pglUseProgram(0);
    ImGuiIO& io = ImGui::GetIO();
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    if (previewFrameValid) {
        float sx0 = std::max(0.0f, previewFrameMin.x);
        float sy0 = std::max(0.0f, previewFrameMin.y);
        float sx1 = std::min(io.DisplaySize.x, previewFrameMax.x);
        float sy1 = std::min(io.DisplaySize.y, previewFrameMax.y);
        if (sx1 > sx0 && sy1 > sy0) {
            glEnable(GL_SCISSOR_TEST);
            glScissor((int)sx0, (int)(io.DisplaySize.y - sy1), std::max(1, (int)(sx1 - sx0)), std::max(1, (int)(sy1 - sy0)));
        }
    }
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, tex);
    glColor4f(1, 1, 1, opacity);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0, io.DisplaySize.x, io.DisplaySize.y, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glBegin(GL_QUADS);
    glTexCoord2f(0, 0); glVertex2f(q[0].x, q[0].y);
    glTexCoord2f(1, 0); glVertex2f(q[1].x, q[1].y);
    glTexCoord2f(1, 1); glVertex2f(q[2].x, q[2].y);
    glTexCoord2f(0, 1); glVertex2f(q[3].x, q[3].y);
    glEnd();
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    if (pglUseProgram) pglUseProgram(0);
    glDisable(GL_BLEND);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_SCISSOR_TEST);
}

static void DrawGlyphQuad(const ImFontGlyph* g, float x0, float y0, float x1, float y1) {
    float du = 0.0f, dv = 0.0f;
    if (fontAtlasW > 1 && fontAtlasH > 1) {
        du = 0.5f / (float)fontAtlasW;
        dv = 0.5f / (float)fontAtlasH;
        if (g->U1 - g->U0 < du * 3.0f) du = 0.0f;
        if (g->V1 - g->V0 < dv * 3.0f) dv = 0.0f;
    }
    float u0 = g->U0 + du, v0 = g->V0 + dv, u1 = g->U1 - du, v1 = g->V1 - dv;
    glTexCoord2f(u0, v0); glVertex2f(x0, y0);
    glTexCoord2f(u1, v0); glVertex2f(x1, y0);
    glTexCoord2f(u1, v1); glVertex2f(x1, y1);
    glTexCoord2f(u0, v1); glVertex2f(x0, y1);
}

static void DrawLineGL(ImFont* font, float size, float x, float y, const std::string& text, float grow = 0.0f) {
    if (!font || font->FontSize < 1.0f) return;
    float scale = size / font->FontSize;
    const char* p = text.c_str();
    while (*p) {
        unsigned cp = DecodeUtf8(p);
        const ImFontGlyph* g = font->FindGlyph((ImWchar)cp);
        if (!g) { x += size * 0.5f; continue; }
        DrawGlyphQuad(g, x + g->X0 * scale - grow, y + g->Y0 * scale - grow, x + g->X1 * scale + grow, y + g->Y1 * scale + grow);
        x += g->AdvanceX * scale;
    }
}

static void DrawTitleRunGL(int face, float size, float x, float y, const std::string& text, float track, float grow) {
    if (!FaceFont(face) || text.empty()) return;
    const char* p = text.c_str();
    int count = 0;
    for (const char* q = p; *q; ) { DecodeUtf8(q); count++; }
    bool gap = false;
    bool per = gLetters && gLetters->kind >= 19;
    float origin = x;
    int index = 0;
    float cur[4] = {1, 1, 1, 1};
    glGetFloatv(GL_CURRENT_COLOR, cur);
    glBegin(GL_QUADS);
    while (*p) {
        unsigned cp = DecodeUtf8(p);
        ImFont* used = nullptr;
        const ImFontGlyph* g = TakeGlyph(face, cp, used);
        if (!g || !used || used->FontSize < 1.0f) { x += size * 0.5f; gap = true; index++; continue; }
        if (gap) x += track * size;
        gap = true;
        float scale = size / used->FontSize;
        float x0 = x + g->X0 * scale - grow;
        float y0 = y + g->Y0 * scale - grow;
        float x1 = x + g->X1 * scale + grow;
        float y1 = y + g->Y1 * scale + grow;
        float lrad = 0.0f;
        float a = cur[3];
        if (per) {
            LetterMove lm = LetterAt(*gLetters, index, count, x - origin, size);
            a = cur[3] * lm.alpha;
            float rcx = (x0 + x1) * 0.5f + lm.ox;
            float rcy = (y0 + y1) * 0.5f + lm.oy;
            float hw = (x1 - x0) * 0.5f * lm.scale * lm.aspect;
            float hh = (y1 - y0) * 0.5f * lm.scale;
            x0 = rcx - hw; y0 = rcy - hh; x1 = rcx + hw; y1 = rcy + hh;
            lrad = lm.rot * 0.01745329252f;
            glEnd();
            glColor4f(cur[0], cur[1], cur[2], a);
            glBegin(GL_QUADS);
        }
        if (a >= 0.004f && x1 > x0 && y1 > y0) {
            if (std::fabs(lrad) > 0.0008f) {
                float pcx = (x0 + x1) * 0.5f, pcy = (y0 + y1) * 0.5f;
                float cs = std::cos(lrad), sn = std::sin(lrad);
                float qx[4] = {x0, x1, x1, x0};
                float qy[4] = {y0, y0, y1, y1};
                float du = 0.0f, dv = 0.0f;
                if (fontAtlasW > 1 && fontAtlasH > 1) {
                    du = 0.5f / (float)fontAtlasW;
                    dv = 0.5f / (float)fontAtlasH;
                }
                float u0 = g->U0 + du, v0 = g->V0 + dv, u1 = g->U1 - du, v1 = g->V1 - dv;
                float us[4] = {u0, u1, u1, u0};
                float vs[4] = {v0, v0, v1, v1};
                for (int k = 0; k < 4; k++) {
                    float dx = qx[k] - pcx, dy = qy[k] - pcy;
                    glTexCoord2f(us[k], vs[k]);
                    glVertex2f(pcx + dx * cs - dy * sn, pcy + dx * sn + dy * cs);
                }
            } else {
                DrawGlyphQuad(g, x0, y0, x1, y1);
            }
        }
        x += g->AdvanceX * scale;
        index++;
    }
    glEnd();
}

static void TitleFlareGL(int face, float size, float x, float y, const std::string& text, float track, float fade) {
    float w = TitleWidth(face, size, text, track);
    if (w < 2.0f) return;
    float x0 = x - size * 0.45f;
    float x1 = x + w + size * 0.70f;
    float mid = y + size * 0.58f;
    float halo = std::max(2.0f, size * 0.10f);
    glDisable(GL_TEXTURE_2D);
    glBegin(GL_QUADS);
    glColor4f(0.55f, 0.78f, 1.0f, 0.28f * fade);
    glVertex2f(x0, mid - halo); glVertex2f(x1, mid - halo); glVertex2f(x1, mid + halo); glVertex2f(x0, mid + halo);
    glColor4f(1.0f, 1.0f, 1.0f, 0.90f * fade);
    float core = std::max(1.0f, size * 0.018f);
    glVertex2f(x0, mid - core); glVertex2f(x1, mid - core); glVertex2f(x1, mid + core); glVertex2f(x0, mid + core);
    glEnd();
    glEnable(GL_TEXTURE_2D);
}

static void TitlePaintGL(int face, float size, float x, float y, const std::string& text, float track,
                         const float fill[3], const float edge[3], float edgeAmt, float shade, float fade = 1.0f,
                         float shadeThick = 1.0f, int look = 0) {
    if (text.empty() || size < 2.0f) return;
    if (shade < 0.0f) shade = 0.0f;
    if (shade > 1.0f) shade = 1.0f;
    if (fade < 0.0f) fade = 0.0f;
    if (fade > 1.0f) fade = 1.0f;
    if (fade < 0.004f) return;
    if (edgeAmt < 0.0f) edgeAmt = 0.0f;
    if (edgeAmt > 0.08f) edgeAmt = 0.08f;
    if (look > 0) {
        float thick = shadeThick;
        if (thick < 0.0f) thick = 0.0f;
        if (thick > 4.0f) thick = 4.0f;
        if (thick < 0.25f) thick = 0.25f;
        InkStep steps[24];
        int n = TitleLookSteps(look, shade, fill, edge, steps, 24);
        for (int i = 0; i < n; i++) {
            const InkStep& s = steps[i];
            glColor4f(s.r, s.g, s.b, s.a * fade);
            DrawTitleRunGL(face, size, x + s.ox * size * thick, y + s.oy * size * thick, text, track, s.grow * size * thick);
        }
        if (look == 8) {
            TitleFlareGL(face, size, x, y, text, track, fade);
            glBindTexture(GL_TEXTURE_2D, (GLuint)(intptr_t)ImGui::GetIO().Fonts->TexID);
        }
        return;
    }
    TitleShell sh = TitleShellOf(size, edgeAmt, shadeThick);
    if (shade > 0.02f) {
        glColor4f(0.0f, 0.0f, 0.0f, shade * 0.22f * fade);
        DrawTitleRunGL(face, size, x, y + sh.shadeY, text, track, sh.shadeGrow);
        glColor4f(0.0f, 0.0f, 0.0f, shade * 0.42f * fade);
        DrawTitleRunGL(face, size, x + size * 0.004f, y + sh.shadeY2, text, track, sh.shadeGrow2);
    }
    if (sh.edgeOuter > 0.2f && edge) {
        glColor4f(edge[0], edge[1], edge[2], 0.40f * fade);
        DrawTitleRunGL(face, size, x, y, text, track, sh.edgeOuter);
        glColor4f(edge[0], edge[1], edge[2], 0.95f * fade);
        DrawTitleRunGL(face, size, x, y, text, track, sh.edgeInner);
    }
    float fr = fill ? fill[0] : 1.0f;
    float fg = fill ? fill[1] : 1.0f;
    float fb = fill ? fill[2] : 1.0f;
    glColor4f(fr, fg, fb, fade);
    DrawTitleRunGL(face, size, x, y, text, track, 0.0f);
}

static void TitleMarksGL(float x0, float y0, float x1, float y1, float weight, int rule, int frame, int motif, const float col[3], const float edgeCol[3], float fade = 1.0f) {
    if ((!rule && !frame && !motif) || !col) return;
    if (fade < 0.0f) fade = 0.0f;
    if (fade > 1.0f) fade = 1.0f;
    if (fade < 0.004f) return;
    float er = edgeCol ? edgeCol[0] : col[0];
    float eg = edgeCol ? edgeCol[1] : col[1];
    float eb = edgeCol ? edgeCol[2] : col[2];
    glDisable(GL_TEXTURE_2D);
    float t = weight < 1.0f ? 1.0f : weight;
    auto solid = [&](float ax, float ay, float bx, float by, float r, float gv, float b, float a) {
        a *= fade;
        if (ax > bx) { float s = ax; ax = bx; bx = s; }
        if (ay > by) { float s = ay; ay = by; by = s; }
        glColor4f(r, gv, b, a);
        glBegin(GL_QUADS);
        glVertex2f(ax, ay); glVertex2f(bx, ay); glVertex2f(bx, by); glVertex2f(ax, by);
        glEnd();
    };
    auto diamond = [&](float cx, float cy, float s, float r, float gv, float b, float a) {
        glColor4f(r, gv, b, a * fade);
        glBegin(GL_TRIANGLES);
        glVertex2f(cx, cy - s); glVertex2f(cx + s, cy); glVertex2f(cx, cy + s);
        glVertex2f(cx, cy - s); glVertex2f(cx, cy + s); glVertex2f(cx - s, cy);
        glEnd();
    };
    float cx = (x0 + x1) * 0.5f;
    float mid = (y0 + y1) * 0.5f;
    float fr = col[0], fg = col[1], fb = col[2];
    if (motif == 5 || motif == 10) {
        float pad = motif == 5 ? t * 1.4f : 0.0f;
        solid(x0 - pad, y0 - pad * 0.35f, x1 + pad, y1 + pad * 0.35f, er, eg, eb, motif == 5 ? 0.55f : 0.38f);
        if (motif == 10) {
            solid(x0, y0, x1, y0 + t, fr, fg, fb, 0.95f);
            solid(x0, y1 - t, x1, y1, fr, fg, fb, 0.95f);
            solid(x0, y0, x0 + t, y1, fr, fg, fb, 0.95f);
            solid(x1 - t, y0, x1, y1, fr, fg, fb, 0.95f);
        }
    }
    if (rule == 1 || rule == 3) solid(x0, y1, x1, y1 + t, fr, fg, fb, 0.92f);
    if (rule == 2 || rule == 3) solid(x0, y0 - t, x1, y0, fr, fg, fb, 0.92f);
    float arm = (x1 - x0) * 0.18f;
    if (arm < t * 3.0f) arm = t * 3.0f;
    if (frame == 1) {
        solid(x0, y0, x0 + arm, y0 + t, fr, fg, fb, 0.92f);
        solid(x0, y0, x0 + t, y0 + arm, fr, fg, fb, 0.92f);
        solid(x1 - arm, y0, x1, y0 + t, fr, fg, fb, 0.92f);
        solid(x1 - t, y0, x1, y0 + arm, fr, fg, fb, 0.92f);
        solid(x0, y1 - t, x0 + arm, y1, fr, fg, fb, 0.92f);
        solid(x0, y1 - arm, x0 + t, y1, fr, fg, fb, 0.92f);
        solid(x1 - arm, y1 - t, x1, y1, fr, fg, fb, 0.92f);
        solid(x1 - t, y1 - arm, x1, y1, fr, fg, fb, 0.92f);
    } else if (frame == 2) {
        solid(x0, y0, x1, y0 + t, fr, fg, fb, 0.92f);
        solid(x0, y1 - t, x1, y1, fr, fg, fb, 0.92f);
        solid(x0, y0, x0 + t, y1, fr, fg, fb, 0.92f);
        solid(x1 - t, y0, x1, y1, fr, fg, fb, 0.92f);
    } else if (frame == 3) {
        float h = (y1 - y0) * 0.35f;
        solid(x0, mid - h, x0 + t, mid + h, fr, fg, fb, 0.92f);
        solid(x1 - t, mid - h, x1, mid + h, fr, fg, fb, 0.92f);
    }
    if (motif == 1) {
        float cap = t * 4.0f;
        solid(x0 - t * 2.0f, y0, x0 - t, y1, fr, fg, fb, 0.95f);
        solid(x0 - t * 2.0f, y0, x0 + cap, y0 + t, fr, fg, fb, 0.95f);
        solid(x0 - t * 2.0f, y1 - t, x0 + cap, y1, fr, fg, fb, 0.95f);
        solid(x1 + t, y0, x1 + t * 2.0f, y1, fr, fg, fb, 0.95f);
        solid(x1 - cap, y0, x1 + t * 2.0f, y0 + t, fr, fg, fb, 0.95f);
        solid(x1 - cap, y1 - t, x1 + t * 2.0f, y1, fr, fg, fb, 0.95f);
    } else if (motif == 2) {
        diamond(cx, y1 + t * 3.6f, t * 2.6f, fr, fg, fb, 0.95f);
    } else if (motif == 3) {
        float inset = (x1 - x0) * 0.08f;
        solid(x0, y1 + t * 0.5f, x1, y1 + t * 1.15f, fr, fg, fb, 0.95f);
        solid(x0 + inset, y1 + t * 2.1f, x1 - inset, y1 + t * 2.7f, fr, fg, fb, 0.95f);
    } else if (motif == 4) {
        for (int i = 1; i <= 3; i++) {
            float o = t * (2.2f + (float)i * 3.1f);
            float s = t * 0.9f;
            solid(x0 - o - s, mid - s, x0 - o + s, mid + s, fr, fg, fb, 0.95f);
            solid(x1 + o - s, mid - s, x1 + o + s, mid + s, fr, fg, fb, 0.95f);
        }
    } else if (motif == 6) {
        for (int i = 0; i < 5; i++) {
            float ox = x0 - t * 7.0f + (float)i * t * 0.9f;
            float oy = y1 - t * 1.2f - (float)i * t * 0.85f;
            solid(ox, oy, ox + t * 1.15f, oy + t * 2.6f, fr, fg, fb, 0.92f);
        }
    } else if (motif == 7) {
        solid(x0 - t * 0.2f, y0, x0 + t * 2.4f, y1, er, eg, eb, 0.95f);
    } else if (motif == 8) {
        auto chev = [&](float ox) {
            solid(ox, mid - t * 3.2f, ox + t, mid, fr, fg, fb, 0.95f);
            solid(ox + t * 0.8f, mid - t * 0.5f, ox + t * 1.8f, mid + t * 3.2f, fr, fg, fb, 0.95f);
        };
        chev(x0 - t * 7.0f);
        chev(x0 - t * 3.6f);
    } else if (motif == 9) {
        float dash = t * 3.0f;
        float step = dash + t * 1.8f;
        if (step < 1.0f) step = 1.0f;
        for (float x = x0; x < x1; x += step) {
            float x2 = x + dash < x1 ? x + dash : x1;
            solid(x, y1, x2, y1 + t, fr, fg, fb, 0.95f);
        }
    } else if (motif == 11) {
        for (int i = -3; i <= 3; i++) {
            if (i == 0) continue;
            float ox = cx + (float)i * t * 3.6f;
            float h = (i % 2 == 0) ? t * 5.0f : t * 3.0f;
            solid(ox - t * 0.4f, y0 - h, ox + t * 0.4f, y0 - t * 0.8f, fr, fg, fb, 0.9f);
        }
    } else if (motif == 12) {
        solid(x0, y1 + t * 0.3f, x1, y1 + t * 1.05f, fr, fg, fb, 0.95f);
        solid(x0, y1 - t * 0.2f, x0 + t, y1 + t * 1.8f, fr, fg, fb, 0.95f);
        solid(x1 - t, y1 - t * 0.2f, x1, y1 + t * 1.8f, fr, fg, fb, 0.95f);
    } else if (motif == 13) {
        float s = t * 2.4f;
        solid(x0 - s * 2.4f, mid - s, x0 - s * 0.4f, mid + s, er, eg, eb, 0.95f);
    } else if (motif == 14) {
        float s = t * 1.1f;
        auto d = [&](float px, float py) { solid(px - s, py - s, px + s, py + s, fr, fg, fb, 0.95f); };
        d(x0, y0); d(x1, y0); d(x0, y1); d(x1, y1);
    } else if (motif == 15) {
        float len = t * 5.5f;
        solid(x0 - len, y0 - t * 0.45f, x0 - t * 0.6f, y0 + t * 0.45f, fr, fg, fb, 0.95f);
        solid(x0 - t * 0.45f, y0 - len, x0 + t * 0.45f, y0 - t * 0.6f, fr, fg, fb, 0.95f);
        solid(x1 + t * 0.6f, y0 - t * 0.45f, x1 + len, y0 + t * 0.45f, fr, fg, fb, 0.95f);
        solid(x1 - t * 0.45f, y0 - len, x1 + t * 0.45f, y0 - t * 0.6f, fr, fg, fb, 0.95f);
        solid(x0 - len, y1 - t * 0.45f, x0 - t * 0.6f, y1 + t * 0.45f, fr, fg, fb, 0.95f);
        solid(x0 - t * 0.45f, y1 + t * 0.6f, x0 + t * 0.45f, y1 + len, fr, fg, fb, 0.95f);
        solid(x1 + t * 0.6f, y1 - t * 0.45f, x1 + len, y1 + t * 0.45f, fr, fg, fb, 0.95f);
        solid(x1 - t * 0.45f, y1 + t * 0.6f, x1 + t * 0.45f, y1 + len, fr, fg, fb, 0.95f);
    }
}

void DrawPreviewSubs(ImVec2 pic0, ImVec2 pic1) {
    subCoversPointer = false;
    std::vector<int> ids;
    ActiveSubs(currentTime, ids);
    if (ids.empty()) return;
    ImFont* font = subtitleFont ? subtitleFont : ImGui::GetFont();
    if (!font || pic1.x - pic0.x < 20) return;
    float size = std::max(16.0f, (pic1.y - pic0.y) * 0.055f) * std::max(0.3f, subStyle.fontScale);
    float maxW = (pic1.x - pic0.x) * 0.82f;
    float lineH = size * 1.18f;
    ImGuiIO& io = ImGui::GetIO();
    if (pglUseProgram) pglUseProgram(0);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, (GLuint)(intptr_t)io.Fonts->TexID);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (previewFrameValid) {
        glEnable(GL_SCISSOR_TEST);
        float sx0 = std::max(0.0f, previewFrameMin.x);
        float sy0 = std::max(0.0f, previewFrameMin.y);
        float sx1 = std::min(io.DisplaySize.x, previewFrameMax.x);
        float sy1 = std::min(io.DisplaySize.y, previewFrameMax.y);
        glScissor((int)sx0, (int)(io.DisplaySize.y - sy1), std::max(1, (int)(sx1 - sx0)), std::max(1, (int)(sy1 - sy0)));
    }
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0, io.DisplaySize.x, io.DisplaySize.y, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    float edge = subStyle.border ? std::max(1.0f, subStyle.borderPx * (size / 48.0f)) : 0.0f;
    float yBottom = pic1.y - (pic1.y - pic0.y) * 0.06f;
    for (int n = (int)ids.size() - 1; n >= 0; n--) {
        std::vector<std::string> lines;
        WrapBalanced(font, size, subs[ids[n]].text, maxW, lines);
        if (lines.empty()) continue;
        float blockH = lineH * (float)lines.size();
        float y = yBottom - blockH;
        float widest = 0;
        for (const auto& ln : lines) widest = std::max(widest, TextWidth(font, size, ln));
        if (subStyle.background) {
            glDisable(GL_TEXTURE_2D);
            float x0 = (pic0.x + pic1.x - widest) * 0.5f - size * 0.35f;
            float x1 = (pic0.x + pic1.x + widest) * 0.5f + size * 0.35f;
            float y0 = y - size * 0.12f;
            float y1 = y + blockH + size * 0.15f;
            float feather = size * 0.16f;
            float L = x0 - feather, R = x1 + feather, T = y0 - feather, B = y1 + feather;
            float pr = subStyle.bg[0], pg = subStyle.bg[1], pb = subStyle.bg[2], pa = Clamp01(subStyle.bgAlpha);
            glBegin(GL_QUADS);
            glColor4f(pr, pg, pb, pa);
            glVertex2f(x0, y0); glVertex2f(x1, y0); glVertex2f(x1, y1); glVertex2f(x0, y1);
            glColor4f(pr, pg, pb, 0); glVertex2f(x0, T); glColor4f(pr, pg, pb, 0); glVertex2f(x1, T);
            glColor4f(pr, pg, pb, pa); glVertex2f(x1, y0); glColor4f(pr, pg, pb, pa); glVertex2f(x0, y0);
            glColor4f(pr, pg, pb, pa); glVertex2f(x0, y1); glColor4f(pr, pg, pb, pa); glVertex2f(x1, y1);
            glColor4f(pr, pg, pb, 0); glVertex2f(x1, B); glColor4f(pr, pg, pb, 0); glVertex2f(x0, B);
            glColor4f(pr, pg, pb, 0); glVertex2f(L, y0); glColor4f(pr, pg, pb, 0); glVertex2f(L, y1);
            glColor4f(pr, pg, pb, pa); glVertex2f(x0, y1); glColor4f(pr, pg, pb, pa); glVertex2f(x0, y0);
            glColor4f(pr, pg, pb, pa); glVertex2f(x1, y0); glColor4f(pr, pg, pb, pa); glVertex2f(x1, y1);
            glColor4f(pr, pg, pb, 0); glVertex2f(R, y1); glColor4f(pr, pg, pb, 0); glVertex2f(R, y0);
            glColor4f(pr, pg, pb, 0); glVertex2f(L, T); glColor4f(pr, pg, pb, 0); glVertex2f(x0, T);
            glColor4f(pr, pg, pb, pa); glVertex2f(x0, y0); glColor4f(pr, pg, pb, 0); glVertex2f(L, y0);
            glColor4f(pr, pg, pb, 0); glVertex2f(x1, T); glColor4f(pr, pg, pb, 0); glVertex2f(R, T);
            glColor4f(pr, pg, pb, 0); glVertex2f(R, y0); glColor4f(pr, pg, pb, pa); glVertex2f(x1, y0);
            glColor4f(pr, pg, pb, 0); glVertex2f(L, y1); glColor4f(pr, pg, pb, pa); glVertex2f(x0, y1);
            glColor4f(pr, pg, pb, pa); glVertex2f(x0, B); glColor4f(pr, pg, pb, 0); glVertex2f(L, B);
            glColor4f(pr, pg, pb, pa); glVertex2f(x1, y1); glColor4f(pr, pg, pb, 0); glVertex2f(R, y1);
            glColor4f(pr, pg, pb, 0); glVertex2f(R, B); glColor4f(pr, pg, pb, pa); glVertex2f(x1, B);
            glEnd();
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, (GLuint)(intptr_t)io.Fonts->TexID);
        }
        if (RectHit(ImVec4((pic0.x + pic1.x - widest) * 0.5f - 8.0f, y - 6.0f,
                           (pic0.x + pic1.x + widest) * 0.5f + 8.0f, y + blockH + 6.0f), ImGui::GetMousePos()))
            subCoversPointer = true;
        float yy = y;
        TitleShell sh = TitleShellOf(size, 0.0f);
        if (edge > 0.2f) {
            sh.edgeOuter = edge * 1.15f;
            sh.edgeInner = edge * 0.55f;
        }
        float shade = 0.46f;
        for (const auto& raw : lines) {
            std::string ln = HasHebrew(raw) ? ReverseUtf8(raw) : raw;
            float x = (pic0.x + pic1.x - TextWidth(font, size, ln)) * 0.5f;
            auto ink = [&](float grow, float ox, float oy, float r, float gv, float b, float a) {
                glColor4f(r, gv, b, a);
                glBegin(GL_QUADS);
                DrawLineGL(font, size, x + ox, yy + oy, ln, grow);
                glEnd();
            };
            ink(sh.shadeGrow, 0.0f, sh.shadeY, 0, 0, 0, shade * 0.22f);
            ink(sh.shadeGrow2, size * 0.004f, sh.shadeY2, 0, 0, 0, shade * 0.42f);
            if (sh.edgeOuter > 0.2f) {
                ink(sh.edgeOuter, 0.0f, 0.0f, subStyle.edge[0], subStyle.edge[1], subStyle.edge[2], 0.40f);
                ink(sh.edgeInner, 0.0f, 0.0f, subStyle.edge[0], subStyle.edge[1], subStyle.edge[2], 0.95f);
            }
            ink(0.0f, 0.0f, 0.0f, subStyle.text[0], subStyle.text[1], subStyle.text[2], 1.0f);
            yy += lineH;
        }
        yBottom = y - size * 0.35f;
    }
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glColor3f(1, 1, 1);
    glDisable(GL_BLEND);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_SCISSOR_TEST);
}

static void DrawPreviewTitles(ImVec2 pic0, ImVec2 pic1) {
    titleHit = ImVec4(0, 0, 0, 0);
    titleHitRot = 0.0f;
    if (pic1.x - pic0.x < 20.0f || pic1.y - pic0.y < 20.0f) return;
    bool any = false;
    for (const auto& card : titles) {
        if (currentTime < card.start || currentTime >= card.start + card.duration) continue;
        if (!card.text.empty() || !card.sub.empty()) { any = true; break; }
    }
    if (!any) return;
    ImGuiIO& io = ImGui::GetIO();
    if (pglUseProgram) pglUseProgram(0);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, (GLuint)(intptr_t)io.Fonts->TexID);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    if (previewFrameValid) {
        glEnable(GL_SCISSOR_TEST);
        float sx0 = std::max(0.0f, previewFrameMin.x);
        float sy0 = std::max(0.0f, previewFrameMin.y);
        float sx1 = std::min(io.DisplaySize.x, previewFrameMax.x);
        float sy1 = std::min(io.DisplaySize.y, previewFrameMax.y);
        glScissor((int)sx0, (int)(io.DisplaySize.y - sy1), std::max(1, (int)(sx1 - sx0)), std::max(1, (int)(sy1 - sy0)));
    }
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0, io.DisplaySize.x, io.DisplaySize.y, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    float fh = pic1.y - pic0.y;
    float fw = pic1.x - pic0.x;
    for (int i = 0; i < (int)titles.size(); i++) {
        const TitleCard& card = titles[i];
        if (card.text.empty() && card.sub.empty()) continue;
        if (currentTime < card.start || currentTime >= card.start + card.duration) continue;
        TitlePlace place = TitlePlaceOf(card.kind, fh);
        float sc = card.typeScale;
        if (sc < 0.25f) sc = 0.25f;
        if (sc > 3.0f) sc = 3.0f;
        place.size *= sc;
        place.subSize *= sc;
        Motion mv = TitleMotion(card, currentTime);
        if (mv.alpha <= 0.004f) continue;
        place.size *= mv.scale;
        place.subSize *= mv.scale;
        std::string main = HasHebrew(card.text) ? ReverseUtf8(card.text) : card.text;
        std::string under = HasHebrew(card.sub) ? ReverseUtf8(card.sub) : card.sub;
        int subFace = (card.scriptLine && titleScript) ? 2 : card.face;
        if (place.look == 3) subFace = 5;
        else if (place.look == 6 || place.look == 7) subFace = 3;
        float subSize = place.subSize * (subFace == 2 ? 1.22f : 1.0f);
        float lineH = place.size * 1.12f;
        float subH = subSize * (subFace == 2 ? 1.28f : 1.12f);
        float block = 0;
        if (!main.empty()) block += lineH;
        if (!under.empty()) block += subH;
        if (block < 1.0f) continue;
        float ax = pic0.x + (card.x + mv.ox * 0.5f) * fw;
        float ay = pic0.y + (card.y + mv.oy * 0.5f) * fh;
        float y = ay - block * 0.5f;
        float mainW = main.empty() ? 0.0f : TitleWidth(card.face, place.size, main, place.track);
        float subW = under.empty() ? 0.0f : TitleWidth(subFace, subSize, under, 0.0f);
        float widest = std::max(mainW, subW);
        float left = place.align == 1 ? ax : ax - widest * 0.5f;
        float lay = card.rot;
        if (lay < -180.0f) lay = -180.0f;
        if (lay > 180.0f) lay = 180.0f;
        bool layTurn = std::fabs(lay) > 0.05f;
        if (layTurn) {
            glPushMatrix();
            glTranslatef(ax, ay, 0.0f);
            glRotatef(lay, 0.0f, 0.0f, 1.0f);
            glTranslatef(-ax, -ay, 0.0f);
        }
        if (place.bar) {
            glDisable(GL_TEXTURE_2D);
            glColor4f(0.03f, 0.04f, 0.05f, 0.72f * mv.alpha);
            float x0 = left - place.size * 0.45f;
            float x1 = left + widest + place.size * 0.45f;
            if (place.align == 0) {
                x0 = ax - widest * 0.5f - place.size * 0.55f;
                x1 = ax + widest * 0.5f + place.size * 0.55f;
            }
            float y0 = y - place.size * 0.18f;
            float y1 = y + block + place.size * 0.12f;
            if (layTurn) {
                glEnable(GL_POLYGON_SMOOTH);
                glHint(GL_POLYGON_SMOOTH_HINT, GL_NICEST);
            }
            glBegin(GL_QUADS);
            glVertex2f(x0, y0); glVertex2f(x1, y0); glVertex2f(x1, y1); glVertex2f(x0, y1);
            glEnd();
            if (layTurn) glDisable(GL_POLYGON_SMOOTH);
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, (GLuint)(intptr_t)io.Fonts->TexID);
        }
        float markX0 = left - place.size * 0.28f;
        float markX1 = left + widest + place.size * 0.28f;
        if (place.align == 0) {
            markX0 = ax - widest * 0.5f - place.size * 0.42f;
            markX1 = ax + widest * 0.5f + place.size * 0.42f;
        }
        float markY0 = y - place.size * 0.08f;
        float markY1 = y + block - place.size * 0.02f;
        if (place.rule || place.frame || place.motif) {
            TitleMarksGL(markX0, markY0, markX1, markY1, place.size * 0.035f, place.rule, place.frame, place.motif, card.fill, card.edge, mv.alpha);
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, (GLuint)(intptr_t)io.Fonts->TexID);
        }
        auto one = [&](const std::string& s, int face, float sz, float yy, float track, bool second) {
            if (s.empty()) return;
            float w = TitleWidth(face, sz, s, track);
            float x = place.align == 1 ? left : ax - w * 0.5f;
            bool spin = std::fabs(mv.rot) > 0.05f;
            if (spin) {
                glPushMatrix();
                glTranslatef(ax, ay, 0.0f);
                glRotatef(mv.rot, 0.0f, 0.0f, 1.0f);
                glTranslatef(-ax, -ay, 0.0f);
            }
            float inkFill[3] = {card.fill[0], card.fill[1], card.fill[2]};
            if (place.look == 4 && second) { inkFill[0] = 0.91f; inkFill[1] = 0.34f; inkFill[2] = 0.28f; }
            LetterAnim la;
            const LetterAnim* prevL = gLetters;
            if (card.anim >= 19) {
                la.kind = card.anim;
                la.local = currentTime - card.start;
                la.dur = card.duration;
                la.speed = card.animSpeed;
                la.fadeOut = card.animOut;
                la.zoom = card.animZoom;
                la.spin = card.animSpin;
                la.lineW = w;
                gLetters = &la;
            }
            if (place.ghost)
                TitlePaintGL(face, sz, x - sz * 0.045f, yy, s, track, card.edge, card.edge, 0.0f, 0.0f, mv.alpha);
            TitlePaintGL(face, sz, x, yy, s, track, inkFill, card.edge, card.edgeAmt, card.shade, mv.alpha, card.shadeThick, place.look);
            gLetters = prevL;
            if (spin) glPopMatrix();
        };
        float top = y;
        if (place.subAbove) {
            one(under, subFace, subSize, y, 0.0f, true);
            if (!under.empty()) y += subH;
            one(main, card.face, place.size, y, place.track, false);
        } else {
            one(main, card.face, place.size, y, place.track, false);
            if (!main.empty()) y += lineH;
            one(under, subFace, subSize, y, 0.0f, true);
        }
        if (i == selectedTitle) {
            float x0 = left - 8.0f;
            float x1 = left + widest + 8.0f;
            float y0 = top - 6.0f;
            float y1 = top + block + 6.0f;
            titleHit = ImVec4(x0, y0, x1, y1);
            titleHitRot = lay;
            titleHitPivot = ImVec2(ax, ay);
            glDisable(GL_TEXTURE_2D);
            glColor3f(1, 1, 1);
            glLineWidth(1.5f);
            glBegin(GL_LINE_LOOP);
            glVertex2f(x0, y0); glVertex2f(x1, y0); glVertex2f(x1, y1); glVertex2f(x0, y1);
            glEnd();
            glEnable(GL_TEXTURE_2D);
            glBindTexture(GL_TEXTURE_2D, (GLuint)(intptr_t)io.Fonts->TexID);
        }
        if (layTurn) glPopMatrix();
    }
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
    glColor3f(1, 1, 1);
    glDisable(GL_BLEND);
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_SCISSOR_TEST);
}

static bool TitleWordsHit(const ImVec2& m) {
    if (subCoversPointer) return false;
    if (titleHit.z <= titleHit.x || titleHit.w <= titleHit.y) return false;
    float rad = titleHitRot * 0.01745329252f;
    if (std::fabs(rad) <= 0.0008f) return RectHit(titleHit, m);
    float cs = std::cos(rad);
    float sn = std::sin(rad);
    float dx = m.x - titleHitPivot.x;
    float dy = m.y - titleHitPivot.y;
    float lx = titleHitPivot.x + dx * cs + dy * sn;
    float ly = titleHitPivot.y - dx * sn + dy * cs;
    return RectHit(titleHit, ImVec2(lx, ly));
}

bool TimelinePointerBusy();

static void UpdateTitlePlace() {
    if (selectedTitle < 0 || selectedTitle >= (int)titles.size() || !previewFrameValid) {
        if (!ImGui::IsMouseDown(0)) titlePosDrag = false;
        return;
    }
    TitleCard& card = titles[selectedTitle];
    ImVec2 m = ImGui::GetMousePos();
    if (titlePosDrag && ImGui::IsMouseDown(0)) {
        float fw = std::max(1.0f, previewFrameMax.x - previewFrameMin.x);
        float fh = std::max(1.0f, previewFrameMax.y - previewFrameMin.y);
        Motion mv = TitleMotion(card, currentTime);
        float visX = (m.x - previewFrameMin.x) / fw;
        float visY = (m.y - previewFrameMin.y) / fh;
        bool hitX = false, hitY = false;
        visX = CenterSnapHalf(visX, fw, hitX);
        visY = CenterSnapHalf(visY, fh, hitY);
        float nx = visX - mv.ox * 0.5f;
        float ny = visY - mv.oy * 0.5f;
        if (nx < 0.04f) nx = 0.04f;
        if (nx > 0.96f) nx = 0.96f;
        if (ny < 0.04f) ny = 0.04f;
        if (ny > 0.96f) ny = 0.96f;
        card.x = nx;
        card.y = ny;
        CenterGuideSet(hitX, hitY);
    } else if (!ImGui::IsMouseDown(0)) {
        titlePosDrag = false;
    } else if (ImGui::IsMouseClicked(0) && !ImGui::GetIO().WantTextInput && !TimelinePointerBusy()) {
        bool inFrame = m.x >= previewFrameMin.x && m.y >= previewFrameMin.y
            && m.x <= previewFrameMax.x && m.y <= previewFrameMax.y;
        if (inFrame) titlePosDrag = true;
    }
}

float SnapTime(int ignore, float proposed) {
    if (proposed < 0) proposed = 0;
    if (!snapEnabled) return proposed;
    float thresh = 10.0f / pixelsPerSecond;
    float best = proposed;
    float bestD = thresh;
    auto test = [&](float target) {
        if (target < -0.001f) return;
        float d = std::fabs(proposed - target);
        if (d < bestD) { bestD = d; best = std::max(0.0f, target); }
    };
    test(0.0f);
    test(currentTime);
    for (int i = 0; i < (int)clips.size(); i++) {
        if (i == ignore) continue;
        if (std::find(groupSkip.begin(), groupSkip.end(), i) != groupSkip.end()) continue;
        test(clips[i].startTime);
        test(clips[i].startTime + clips[i].duration);
    }
    return best;
}

float SnapStart(int ignore, float dur, float proposed) {
    if (proposed < 0) proposed = 0;
    if (!snapEnabled) return proposed;
    float thresh = 10.0f / pixelsPerSecond;
    float best = proposed;
    float bestD = thresh;
    auto test = [&](float targetStart) {
        if (targetStart < -0.001f) return;
        float d = std::fabs(proposed - targetStart);
        if (d < bestD) { bestD = d; best = std::max(0.0f, targetStart); }
    };
    test(0.0f);
    test(currentTime);
    test(currentTime - dur);
    for (int i = 0; i < (int)clips.size(); i++) {
        if (i == ignore) continue;
        if (std::find(groupSkip.begin(), groupSkip.end(), i) != groupSkip.end()) continue;
        float s = clips[i].startTime;
        float e = s + clips[i].duration;
        test(e);
        test(s);
        test(s - dur);
        test(e - dur);
    }
    return best;
}

static float ButtToNeighbor(int track, int ignore, float dur, float start) {
    if (dur < 0.05f) dur = 0.05f;
    if (start < 0.0f) start = 0.0f;
    float reach = 0.35f;
    float best = start;
    float bestD = reach;
    for (int i = 0; i < (int)clips.size(); i++) {
        if (i == ignore || clips[i].track != track) continue;
        float s = clips[i].startTime;
        float e = s + clips[i].duration;
        float dEnd = std::fabs(start - e);
        if (dEnd > 0.0004f && dEnd < bestD) { bestD = dEnd; best = std::max(0.0f, e); }
        float dStart = std::fabs((start + dur) - s);
        if (dStart > 0.0004f && dStart < bestD) { bestD = dStart; best = std::max(0.0f, s - dur); }
    }
    return best;
}

static void ClearGroupDrag() {
    groupClipDrag.clear();
    groupSubDrag.clear();
    groupSkip.clear();
    groupAnchor = 0;
}

static void CaptureGroupDrag(int clipLeader, int subLeader) {
    ClearGroupDrag();
    if (clipLeader >= 0 && clipLeader < (int)clips.size())
        groupAnchor = clips[clipLeader].startTime;
    else if (subLeader >= 0 && subLeader < (int)subs.size())
        groupAnchor = subs[subLeader].start;
    for (int i : selection) {
        if (i < 0 || i >= (int)clips.size()) continue;
        groupClipDrag.push_back({i, clips[i].startTime});
        groupSkip.push_back(i);
    }
    if (clipLeader >= 0 && std::find(groupSkip.begin(), groupSkip.end(), clipLeader) == groupSkip.end()
        && clipLeader < (int)clips.size()) {
        groupClipDrag.push_back({clipLeader, clips[clipLeader].startTime});
        groupSkip.push_back(clipLeader);
    }
    for (int i : subSelection) {
        if (i < 0 || i >= (int)subs.size()) continue;
        groupSubDrag.push_back({i, subs[i].start});
    }
    if (subLeader >= 0 && subLeader < (int)subs.size()) {
        bool have = false;
        for (const auto& g : groupSubDrag) if (g.idx == subLeader) have = true;
        if (!have) groupSubDrag.push_back({subLeader, subs[subLeader].start});
    }
}

static void ApplyGroupDelta(float delta) {
    float earliest = 1e9f;
    for (const auto& g : groupClipDrag) earliest = std::min(earliest, g.orig);
    for (const auto& g : groupSubDrag) earliest = std::min(earliest, g.orig);
    if (earliest < 1e8f && earliest + delta < 0) delta = -earliest;
    for (const auto& g : groupClipDrag) {
        if (g.idx >= 0 && g.idx < (int)clips.size()) clips[g.idx].startTime = g.orig + delta;
    }
    for (const auto& g : groupSubDrag) {
        if (g.idx >= 0 && g.idx < (int)subs.size()) subs[g.idx].start = g.orig + delta;
    }
}

static void PushAfter(float at, float delta, float floorT) {
    if (delta > -0.001f && delta < 0.001f) return;
    auto shift = [&](float& t) {
        if (t + 0.001f < at) return;
        float n = t + delta;
        if (n < floorT) n = floorT;
        if (n < 0) n = 0;
        t = n;
    };
    for (Clip& c : clips) shift(c.startTime);
    for (Subtitle& s : subs) shift(s.start);
    for (TitleCard& t : titles) shift(t.start);
    for (BusSegment& b : bus) shift(b.start);
    for (OverlayFx& o : gOverlays) shift(o.start);
}

static bool FindInsertPoint(int track, float dropT, float& at, float& rightStart) {
    std::vector<int> ids;
    for (int i = 0; i < (int)clips.size(); i++)
        if (clips[i].track == track) ids.push_back(i);
    if ((int)ids.size() < 2) return false;
    std::sort(ids.begin(), ids.end(), [](int a, int b) {
        if (clips[a].startTime != clips[b].startTime) return clips[a].startTime < clips[b].startTime;
        return a < b;
    });
    float tol = std::max(0.2f, 16.0f / std::max(1.0f, pixelsPerSecond));
    for (size_t k = 0; k + 1 < ids.size(); k++) {
        const Clip& L = clips[ids[k]];
        const Clip& R = clips[ids[k + 1]];
        float endL = L.startTime + L.duration;
        float startR = R.startTime;
        float zone0 = endL - tol;
        float zone1 = std::max(endL, startR) + tol;
        if (startR > endL + 0.03f) zone1 = startR + tol;
        if (zone0 < L.startTime + 0.05f) zone0 = L.startTime + 0.05f;
        if (dropT < zone0 || dropT > zone1) continue;
        at = std::max(0.0f, endL);
        rightStart = startR;
        return true;
    }
    return false;
}

static void AddClipOnTrack(Clip c, float dropT) {
    if (dropT < 0) dropT = 0;
    float at = 0, rightStart = 0;
    if (FindInsertPoint(c.track, dropT, at, rightStart)) {
        float dur = std::max(0.05f, c.duration);
        float delta = (at + dur) - rightStart;
        PushAfter(std::min(at, rightStart), delta, at);
        c.startTime = at;
    } else {
        c.startTime = SnapStart(-1, c.duration, dropT);
        c.startTime = ButtToNeighbor(c.track, -1, c.duration, c.startTime);
    }
    clips.push_back(c);
}

void EnsureEnvelope(Clip& c) {
    if (c.volume.empty()) {
        c.volume.push_back({0.0f, 1.0f});
        c.volume.push_back({1.0f, 1.0f});
    }
}

float EnvAtNorm(const Clip& c, float n) {
    if (c.volume.empty()) return 1.0f;
    if (n <= c.volume.front().norm) return c.volume.front().gain;
    if (n >= c.volume.back().norm) return c.volume.back().gain;
    for (size_t i = 1; i < c.volume.size(); i++) {
        if (n <= c.volume[i].norm) {
            float d = c.volume[i].norm - c.volume[i - 1].norm;
            float u = d > 0.0001f ? (n - c.volume[i - 1].norm) / d : 0.0f;
            return c.volume[i - 1].gain + (c.volume[i].gain - c.volume[i - 1].gain) * u;
        }
    }
    return c.volume.back().gain;
}

bool IsSelected(int i) {
    return std::find(selection.begin(), selection.end(), i) != selection.end();
}

void AddBusSegment(float start, float dur) {
    if (start < 0) start = 0;
    if (dur < 0.2f) dur = 0.2f;
    BusSegment s;
    s.start = start;
    s.duration = dur;
    bus.push_back(s);
    selectedBus = (int)bus.size() - 1;
    selectedClip = -1;
    selection.clear();
    contextClip = -1;
    selectedSub = -1;
    subSelection.clear();
    mediaSel.clear();
    gOverlaySel = -1;
    selectedTitle = -1;
}

void CopyBusGrade() {
    if (selectedBus < 0 || selectedBus >= (int)bus.size()) {
        previewStatus = "Select a bus segment";
        return;
    }
    const BusSegment src = bus[selectedBus];
    int n = 0;
    for (int i = 0; i < (int)bus.size(); i++) {
        if (i == selectedBus) continue;
        bus[i].lightness = src.lightness;
        bus[i].contrast = src.contrast;
        bus[i].warmth = src.warmth;
        bus[i].tint = src.tint;
        bus[i].saturation = src.saturation;
        bus[i].shadow = src.shadow;
        bus[i].grain = src.grain;
        bus[i].sharpen = src.sharpen;
        n++;
    }
    previewStatus = n > 0 ? "Bus grade copied" : "No other bus segments";
}

bool panelPointerLock = false;

static bool ForeignName(const char* n) {
    return n && strncmp(n, "Editor", 6) != 0 && strcmp(n, "Debug##Default") != 0;
}

bool TimelinePointerBusy() {
    if (panelPointerLock) return true;
    ImVec2 m = ImGui::GetMousePos();
    if (previewCinema && RectHit(cinemaRect, m)) return true;
    auto inside = [&](const ImVec4& r) {
        return r.z > r.x + 1.0f && m.x >= r.x - 8.0f && m.y >= r.y - 8.0f && m.x <= r.z + 8.0f && m.y <= r.w + 8.0f;
    };
    if (busPanelHoldsMouse || (busGradeOpen && inside(busPanelRect))) return true;
    if (gsPanelHolds || (gsPanelOpen && inside(gsPanelRect))) return true;
    if (xformHolds || (xformOpen && inside(xformRect))) return true;
    if (subPanelHolds || (subEditorOpen && inside(subPanelRect)) || (subStyleOpen && inside(subStyleRect))) return true;
    if (titlePanelHolds || (titleEditorOpen && inside(titlePanelRect))) return true;
    if (animPanelHolds || (animOpen && inside(animPanelRect))) return true;
    if (mediaPanelOpen && inside(mediaPanelRect)) return true;
    if (audioPanelOpen && inside(audioPanelRect)) return true;
    if (floatMediaOpen && inside(floatMediaRect)) return true;
    if (colorHolds || (colorOpen && inside(colorRect))) return true;
    if (ovPanelHolds || (ovPanelOpen && inside(ovPanelRect))) return true;
    if (clipFxHolds || (clipFxOpen && inside(clipFxRect))) return true;
    if (rampOpen && inside(rampRect)) return true;
    if (maskHolds || (maskOpen && inside(maskRect))) return true;
    ImGuiContext& g = *GImGui;
    for (int wi = 0; wi < g.Windows.Size; wi++) {
        ImGuiWindow* w = g.Windows[wi];
        if (!w || !w->WasActive) continue;
        if (w->Flags & (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Tooltip)) continue;
        if (!ForeignName(w->Name)) continue;
        if (m.x < w->Pos.x - 6.0f || m.y < w->Pos.y - 6.0f) continue;
        if (m.x > w->Pos.x + w->Size.x + 6.0f || m.y > w->Pos.y + w->Size.y + 6.0f) continue;
        return true;
    }
    if (g.ActiveIdWindow && ForeignName(g.ActiveIdWindow->Name)) return true;
    if (g.HoveredWindow && ForeignName(g.HoveredWindow->Name)) return true;
    return false;
}

static void ClearTimelineDrags() {
    draggingClip = -1;
    draggingBus = -1;
    trimmingClip = -1;
    trimmingBus = -1;
    dragVolClip = -1;
    dragVolPt = -1;
    dragVolRole = 0;
    fadeDragClip = -1;
    draggingOv = -1;
    trimmingOv = -1;
    draggingSub = -1;
    trimmingSub = -1;
    draggingTitle = -1;
    trimmingTitle = -1;
    draggingPlayhead = false;
    ovDragMode = 0;
    ovDragIndex = -1;
    xformDrag = 0;
    maskDrag = 0;
    CenterDragStop();
    marqueeLive = false;
    marqueeKind = 0;
    marqueeMoved = false;
    groupClipDrag.clear();
    groupSubDrag.clear();
    groupSkip.clear();
}

struct UiShield {
    bool on = false;
    struct C {
        float start, dur, off, gsX, gsY, gsSc, gsAsp, gsRot;
        int track;
        std::vector<VolPoint> vol;
    };
    std::vector<C> clips;
    std::vector<float> bS, bD, sS, sD, oS, oD, oX, oY, oSc, oRot;
};

static UiShield uiShield;

static void CaptureUiShield() {
    uiShield.on = true;
    uiShield.clips.clear();
    uiShield.clips.reserve(clips.size());
    for (const Clip& c : clips) {
        UiShield::C s;
        s.start = c.startTime;
        s.dur = c.duration;
        s.off = c.sourceOffset;
        s.track = c.track;
        s.gsX = c.gsX;
        s.gsY = c.gsY;
        s.gsSc = c.gsScale;
        s.gsAsp = c.gsAspect;
        s.gsRot = c.gsRot;
        s.vol = c.volume;
        uiShield.clips.push_back(std::move(s));
    }
    uiShield.bS.clear();
    uiShield.bD.clear();
    for (const auto& b : bus) { uiShield.bS.push_back(b.start); uiShield.bD.push_back(b.duration); }
    uiShield.sS.clear();
    uiShield.sD.clear();
    for (const auto& s : subs) { uiShield.sS.push_back(s.start); uiShield.sD.push_back(s.duration); }
    uiShield.oS.clear();
    uiShield.oD.clear();
    uiShield.oX.clear();
    uiShield.oY.clear();
    uiShield.oSc.clear();
    uiShield.oRot.clear();
    for (const auto& o : gOverlays) {
        uiShield.oS.push_back(o.start);
        uiShield.oD.push_back(o.duration);
        uiShield.oX.push_back(o.x);
        uiShield.oY.push_back(o.y);
        uiShield.oSc.push_back(o.scale);
        uiShield.oRot.push_back(o.rot);
    }
}

static bool PanelUnderPointer(bool& keepOv, bool& keepGs) {
    keepOv = false;
    keepGs = false;
    ImGuiContext& g = *GImGui;
    if (!g.ActiveId || !g.ActiveIdWindow || !ForeignName(g.ActiveIdWindow->Name)) return false;
    const char* n = g.ActiveIdWindow->Name;
    if (!strcmp(n, "Overlay")) { keepOv = true; return true; }
    if (!strcmp(n, "Transform") || !strcmp(n, "Green screen")) { keepGs = true; return true; }
    if (!strcmp(n, "Bus grade") || !strcmp(n, "Subtitle") || !strcmp(n, "Subtitle style")
        || !strcmp(n, "Audio Effects") || !strcmp(n, "Clip color") || !strcmp(n, "Library clip")
        || !strcmp(n, "Title") || (strstr(n, "###Title") != nullptr) || !strcmp(n, "Animation")
        || !strcmp(n, "Speed Ramp")
        || (strstr(n, "###ClipFx") != nullptr) || (strstr(n, "###Mask") != nullptr))
        return true;
    return false;
}

static void RestoreUiShield() {
    bool keepOv = false, keepGs = false;
    bool panel = PanelUnderPointer(keepOv, keepGs);
    if (panel && ImGui::IsMouseDown(0)) panelPointerLock = true;
    if (!panel || !uiShield.on) return;
    if (uiShield.clips.size() == clips.size()) {
        for (size_t i = 0; i < clips.size(); i++) {
            const auto& s = uiShield.clips[i];
            clips[i].startTime = s.start;
            clips[i].duration = s.dur;
            clips[i].sourceOffset = s.off;
            clips[i].track = s.track;
            clips[i].volume = s.vol;
            if (!keepGs) {
                clips[i].gsX = s.gsX;
                clips[i].gsY = s.gsY;
                clips[i].gsScale = s.gsSc;
                clips[i].gsAspect = s.gsAsp;
                clips[i].gsRot = s.gsRot;
            }
        }
    }
    if (uiShield.bS.size() == bus.size()) {
        for (size_t i = 0; i < bus.size(); i++) {
            bus[i].start = uiShield.bS[i];
            bus[i].duration = uiShield.bD[i];
        }
    }
    if (uiShield.sS.size() == subs.size()) {
        for (size_t i = 0; i < subs.size(); i++) {
            subs[i].start = uiShield.sS[i];
            subs[i].duration = uiShield.sD[i];
        }
    }
    if (uiShield.oS.size() == gOverlays.size()) {
        for (size_t i = 0; i < gOverlays.size(); i++) {
            gOverlays[i].start = uiShield.oS[i];
            gOverlays[i].duration = uiShield.oD[i];
            if (!keepOv) {
                gOverlays[i].x = uiShield.oX[i];
                gOverlays[i].y = uiShield.oY[i];
                gOverlays[i].scale = uiShield.oSc[i];
                gOverlays[i].rot = uiShield.oRot[i];
            }
        }
    }
    ClearTimelineDrags();
}

static void UnselectAll() {
    selection.clear();
    selectedClip = -1;
    contextClip = -1;
    subSelection.clear();
    selectedSub = -1;
    selectedBus = -1;
    mediaSel.clear();
    gOverlaySel = -1;
    selectedTitle = -1;
    selectedFx = -1;
}

static int SelectedObjectCount() {
    int n = (int)selection.size() + (int)subSelection.size() + (int)mediaSel.size();
    if (selectedBus >= 0) n++;
    if (gOverlaySel >= 0) n++;
    if (selectedTitle >= 0) n++;
    return n;
}

static bool UnselectIfMany() {
    if (SelectedObjectCount() <= 1) return false;
    UnselectAll();
    return true;
}

static void ClearLaneRivals() {
    selectedBus = -1;
    mediaSel.clear();
    gOverlaySel = -1;
    selectedTitle = -1;
    selectedFx = -1;
}

static void FocusOverlay(int i) {
    gOverlaySel = i;
    selectedClip = -1;
    selection.clear();
    contextClip = -1;
    selectedBus = -1;
    selectedSub = -1;
    subSelection.clear();
    mediaSel.clear();
    selectedTitle = -1;
    selectedFx = -1;
}

static void DeleteOverlayIndex(int id) {
    if (id < 0 || id >= (int)gOverlays.size()) return;
    gOverlays.erase(gOverlays.begin() + id);
    if (gOverlaySel == id) gOverlaySel = -1;
    else if (gOverlaySel > id) gOverlaySel--;
    if (ovPanel == id) { ovPanel = -1; ovPanelOpen = false; }
    else if (ovPanel > id) ovPanel--;
    if (draggingOv == id) draggingOv = -1;
    else if (draggingOv > id) draggingOv--;
    if (trimmingOv == id) trimmingOv = -1;
    else if (trimmingOv > id) trimmingOv--;
    if (ovDragIndex == id) { ovDragIndex = -1; ovDragMode = 0; }
    else if (ovDragIndex > id) ovDragIndex--;
    fxHover = -1;
}

void SelectOnly(int i) {
    selection.clear();
    mediaSel.clear();
    if (i >= 0) selection.push_back(i);
    selectedClip = i;
    selectedBus = -1;
    selectedSub = -1;
    subSelection.clear();
    gOverlaySel = -1;
    selectedTitle = -1;
    selectedFx = -1;
}

void ToggleSelect(int i) {
    auto it = std::find(selection.begin(), selection.end(), i);
    if (it == selection.end()) selection.push_back(i);
    else selection.erase(it);
    selectedClip = i;
    selectedBus = -1;
    selectedSub = -1;
    subSelection.clear();
    mediaSel.clear();
    gOverlaySel = -1;
    selectedTitle = -1;
    selectedFx = -1;
}

static bool ScreenHit(ImVec2 a, ImVec2 b, ImVec2 c0, ImVec2 c1) {
    float x0 = a.x < b.x ? a.x : b.x;
    float x1 = a.x < b.x ? b.x : a.x;
    float y0 = a.y < b.y ? a.y : b.y;
    float y1 = a.y < b.y ? b.y : a.y;
    return x0 < c1.x && x1 > c0.x && y0 < c1.y && y1 > c0.y;
}

static void BeginMarquee(int kind, ImVec2 p) {
    marqueeKind = kind;
    marqueeStart = p;
    marqueeLive = true;
    marqueeMoved = false;
}

static void ApplyMarquee(ImVec2 m) {
    int prev = selectedSub;
    selection.clear();
    selectedClip = -1;
    ClearLaneRivals();
    subSelection.clear();
    selectedSub = -1;
    auto consider = [&](int i, float originX, float originY) {
        float x = originX + clips[i].startTime * pixelsPerSecond;
        float w = std::max(24.0f, clips[i].duration * pixelsPerSecond);
        ImVec2 c0(x, originY);
        float vis = kClipBody;
        if (clips[i].audioOpen) vis += kClipGap + kClipWave;
        ImVec2 c1(x + w, originY + vis);
        if (!ScreenHit(marqueeStart, m, c0, c1)) return;
        selection.push_back(i);
    };
    for (int i = 0; i < (int)clips.size(); i++) {
        int tr = clips[i].track;
        int slot = GsSlotOf(tr);
        if (slot >= 0) consider(i, gsOriginSlot[slot], gsLaneYSlot[slot] + 4.0f);
        else if ((IsVideoTrack(tr) || IsAudioTrack(tr)) && tr < 17 && trackLaneH[tr] > 1.0f)
            consider(i, trackLanePos[tr].x, trackLanePos[tr].y);
    }
    for (int i = 0; i < (int)subs.size(); i++) {
        float x = subsOriginX + subs[i].start * pixelsPerSecond;
        float w = std::max(28.0f, subs[i].duration * pixelsPerSecond);
        ImVec2 c0(x, subsLaneY + 4.0f);
        ImVec2 c1(x + w, subsLaneY + 4.0f + 34.0f);
        if (!ScreenHit(marqueeStart, m, c0, c1)) continue;
        subSelection.push_back(i);
    }
    if (!selection.empty()) {
        selectedClip = selection.back();
        selectedFx = -1;
    }
    if (!subSelection.empty()) {
        selectedSub = subSelection.back();
        if (subEditorOpen && selectedSub != prev) {
            editingSub = selectedSub;
            LoadSubEditor(subs[selectedSub].text);
        }
    }
}

int ClipBelow(int above, float t) {
    if (above < 0 || above >= (int)clips.size()) return -1;
    int track = clips[above].track;
    int best = -1;
    int bestTrack = 99;
    for (int i = 0; i < (int)clips.size(); i++) {
        if (i == above || clips[i].track >= 3 || clips[i].track <= track) continue;
        if (t < clips[i].startTime || t >= clips[i].startTime + clips[i].duration) continue;
        if (clips[i].track < bestTrack) { bestTrack = clips[i].track; best = i; }
    }
    return best;
}

static int TopPictureAt(float t, int& plate) {
    plate = -1;
    int top = -1;
    int bestTrack = 99;
    for (int i = 0; i < (int)clips.size(); i++) {
        if (clips[i].track >= 3) continue;
        if (t < clips[i].startTime || t >= clips[i].startTime + clips[i].duration) continue;
        if (clips[i].track <= bestTrack) {
            bestTrack = clips[i].track;
            top = i;
        }
    }
    if (top >= 0) {
        int mid = clips[top].mediaId;
        if (mid >= 0 && mid < (int)media.size() && SolidHasAlpha(media[mid].path)) {
            plate = top;
            top = ClipBelow(plate, t);
        }
    }
    return top;
}

static void RoutePreviewClip(float t, int& top, int& plate, int& drive) {
    top = TopPictureAt(t, plate);
    drive = top;
    fxOther = -1;
    fxActiveId.clear();
    fxProgress = 0;
    if (top < 0) return;
    int ta = -1, tb = -1;
    float prog = 0;
    std::string tid;
    if (!TransitionForClip(top, t, ta, tb, prog, tid)) return;
    drive = tb;
    fxOther = ta;
    fxProgress = prog;
    fxActiveId = tid;
}

static float ClipOverlap(int i, int j, float& t0, float& t1) {
    t0 = t1 = 0.0f;
    if (i < 0 || j < 0 || i >= (int)clips.size() || j >= (int)clips.size()) return 0.0f;
    t0 = std::max(clips[i].startTime, clips[j].startTime);
    t1 = std::min(clips[i].startTime + clips[i].duration, clips[j].startTime + clips[j].duration);
    return t1 - t0;
}

static bool FxKnownClip(int i) {
    return i >= 0 && i < (int)clips.size() && !clips[i].fxOut.empty() && FxKnown(clips[i].fxOut.c_str());
}

int FxPartner(int i) {
    if (i < 0 || i >= (int)clips.size() || clips[i].track >= 3) return -1;
    int best = -1;
    float bestScore = 1.0e9f;
    for (int j = 0; j < (int)clips.size(); j++) {
        if (j == i || clips[j].track >= 3 || clips[j].track == clips[i].track) continue;
        float t0 = 0, t1 = 0;
        float ov = ClipOverlap(i, j, t0, t1);
        if (ov < 0.05f) continue;
        int lower = (clips[i].track <= clips[j].track) ? i : j;
        int higher = (lower == i) ? j : i;
        int carrier = -1;
        if (FxKnownClip(lower) && std::fabs(clips[lower].fxDur - ov) <= 0.15f) carrier = lower;
        else if (FxKnownClip(higher) && std::fabs(clips[higher].fxDur - ov) <= 0.15f) carrier = higher;
        if (carrier < 0) continue;
        float score = std::fabs(ov - clips[carrier].fxDur);
        score += std::abs(clips[j].track - clips[i].track) * 0.0001f;
        if (score < bestScore) {
            bestScore = score;
            best = j;
        }
    }
    return best;
}

static int PairCarrier(int i, int j) {
    float t0 = 0, t1 = 0;
    float ov = ClipOverlap(i, j, t0, t1);
    if (ov < 0.05f) return -1;
    int lower = (clips[i].track <= clips[j].track) ? i : j;
    int higher = (lower == i) ? j : i;
    if (FxKnownClip(lower) && std::fabs(clips[lower].fxDur - ov) <= 0.15f) return lower;
    if (FxKnownClip(higher) && std::fabs(clips[higher].fxDur - ov) <= 0.15f) return higher;
    return -1;
}

static bool TransitionMarkBox(int clip, ImVec2 cp0, ImVec2 cp1, ImVec2& a, ImVec2& b, int& owner) {
    owner = -1;
    if (clip < 0 || clip >= (int)clips.size()) return false;
    float mx = ImGui::GetMousePos().x;
    bool found = false;
    for (int j = 0; j < (int)clips.size(); j++) {
        if (j == clip || clips[j].track >= 3 || clips[j].track == clips[clip].track) continue;
        int carrier = PairCarrier(clip, j);
        if (carrier < 0) continue;
        float t0 = 0, t1 = 0;
        if (ClipOverlap(clip, j, t0, t1) < 0.05f) continue;
        float x0 = cp0.x + (t0 - clips[clip].startTime) * pixelsPerSecond;
        float x1 = cp0.x + (t1 - clips[clip].startTime) * pixelsPerSecond;
        if (x0 < cp0.x) x0 = cp0.x;
        if (x1 > cp1.x) x1 = cp1.x;
        if (x1 - x0 < 3.0f) continue;
        if (!found || (mx >= x0 && mx <= x1)) {
            a = ImVec2(x0, cp0.y);
            b = ImVec2(x1, cp1.y);
            owner = carrier;
            found = true;
            if (mx >= x0 && mx <= x1) return true;
        }
    }
    return found;
}

static void DrawTransitionMark(ImDrawList* dl, ImVec2 cp0, ImVec2 cp1, int clip) {
    if (!dl || clip < 0 || clip >= (int)clips.size()) return;
    for (int j = 0; j < (int)clips.size(); j++) {
        if (j == clip || clips[j].track >= 3 || clips[j].track == clips[clip].track) continue;
        int carrier = PairCarrier(clip, j);
        if (carrier < 0) continue;
        float t0 = 0, t1 = 0;
        if (ClipOverlap(clip, j, t0, t1) < 0.05f) continue;
        float x0 = cp0.x + (t0 - clips[clip].startTime) * pixelsPerSecond;
        float x1 = cp0.x + (t1 - clips[clip].startTime) * pixelsPerSecond;
        if (x0 < cp0.x) x0 = cp0.x;
        if (x1 > cp1.x) x1 = cp1.x;
        if (x1 - x0 < 3.0f) continue;
        ImVec2 a(x0, cp0.y);
        ImVec2 b(x1, cp1.y);
        bool on = carrier == selectedFx;
        dl->AddRectFilled(a, b, on ? IM_COL32(255, 210, 90, 180) : IM_COL32(255, 168, 32, 120));
        dl->AddLine(ImVec2(a.x, a.y), ImVec2(a.x, b.y), IM_COL32(255, 220, 140, 255), 2.0f);
        dl->AddLine(ImVec2(b.x, a.y), ImVec2(b.x, b.y), IM_COL32(255, 220, 140, 255), 2.0f);
        if (on) dl->AddRect(a, b, IM_COL32(255, 255, 255, 255), 0.0f, 0, 2.0f);
    }
}

int OverlapPartner(int i) {
    if (i < 0 || i >= (int)clips.size()) return -1;
    const Clip& a = clips[i];
    if (a.track >= 3) return -1;
    float a0 = a.startTime;
    float a1 = a0 + a.duration;
    int best = -1;
    int bestDist = 99;
    float bestOv = 0.05f;
    for (int j = 0; j < (int)clips.size(); j++) {
        if (j == i || clips[j].track >= 3 || clips[j].track == a.track) continue;
        float b0 = clips[j].startTime;
        float b1 = b0 + clips[j].duration;
        float ov = std::min(a1, b1) - std::max(a0, b0);
        if (ov < 0.05f) continue;
        int dist = std::abs(clips[j].track - a.track);
        if (dist < bestDist || (dist == bestDist && ov > bestOv)) {
            bestDist = dist;
            bestOv = ov;
            best = j;
        }
    }
    return best;
}

bool TransitionForClip(int clip, float t, int& a, int& b, float& progress, std::string& id) {
    a = b = -1;
    progress = 0;
    id.clear();
    if (clip < 0 || clip >= (int)clips.size()) return false;
    int best = -1;
    float bestScore = 1.0e9f;
    float bestT0 = 0, bestT1 = 0;
    for (int other = 0; other < (int)clips.size(); other++) {
        if (other == clip || clips[other].track >= 3 || clips[other].track == clips[clip].track) continue;
        float t0 = 0, t1 = 0;
        float ov = ClipOverlap(clip, other, t0, t1);
        if (ov < 0.05f || t < t0 || t >= t1) continue;
        int carrier = PairCarrier(clip, other);
        if (carrier < 0) continue;
        float score = std::fabs(clips[carrier].fxDur - ov);
        if (score < bestScore) {
            bestScore = score;
            best = other;
            bestT0 = t0;
            bestT1 = t1;
        }
    }
    if (best < 0) return false;
    int carrier = PairCarrier(clip, best);
    if (carrier < 0) return false;
    int outgoing = clip;
    int incoming = best;
    if (clips[best].startTime < clips[clip].startTime - 0.001f) {
        outgoing = best;
        incoming = clip;
    }
    a = outgoing;
    b = incoming;
    progress = (t - bestT0) / (bestT1 - bestT0);
    if (progress < 0) progress = 0;
    if (progress > 1) progress = 1;
    id = clips[carrier].fxOut;
    return true;
}

float ClipLocalTime(int clipIdx, float timelineT) {
    const Clip& c = clips[clipIdx];
    float local = timelineT - c.startTime;
    if (local < 0) local = 0;
    if (local > c.duration) local = std::max(0.0f, c.duration - 0.001f);
    return local;
}

int CountSelectedJoins() {
    int n = 0;
    for (int i : selection) {
        int j = OverlapPartner(i);
        if (j > i && IsSelected(j)) n++;
    }
    return n;
}

int ApplyFxToSelection(const char* id, float dur) {
    (void)dur;
    int n = 0;
    std::vector<int> sel;
    for (int i : selection) {
        if (i < 0 || i >= (int)clips.size() || clips[i].track >= 3) continue;
        sel.push_back(i);
    }
    bool apply = id && id[0] && FxKnown(id);
    if (apply) {
        for (int i : sel) {
            clips[i].fxOut.clear();
            clips[i].fxDur = 0;
        }
    }
    std::vector<int> used;
    for (int a = 0; a < (int)sel.size(); a++) {
        for (int b = a + 1; b < (int)sel.size(); b++) {
            int i = sel[a];
            int j = sel[b];
            if (clips[j].track == clips[i].track) continue;
            float t0 = 0, t1 = 0;
            float ov = ClipOverlap(i, j, t0, t1);
            if (ov < 0.05f) continue;
            int prefer = (clips[i].track <= clips[j].track) ? i : j;
            int other = (prefer == i) ? j : i;
            int carrier = -1;
            if (std::find(used.begin(), used.end(), prefer) == used.end()) carrier = prefer;
            else if (std::find(used.begin(), used.end(), other) == used.end()) carrier = other;
            if (carrier < 0) continue;
            used.push_back(carrier);
            if (apply) {
                clips[carrier].fxOut = id;
                clips[carrier].fxDur = std::max(0.05f, ov);
            } else {
                clips[i].fxOut.clear();
                clips[j].fxOut.clear();
            }
            n++;
        }
    }
    return n;
}

void SetClipSpeed(Clip& c, float sp) {
    sp = ClampPlaySpeed(sp);
    float span = std::max(0.05f, SourceSpan(c));
    c.ramp = false;
    c.speed = sp;
    c.duration = std::max(0.1f, span / sp);
    shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
    if (player) player->lastPts = -1;
    ResetAudioSync();
#endif
}

static std::vector<int> RampTargets(int idx) {
    std::vector<int> ids;
    bool inside = false;
    for (int i : selection) if (i == idx) inside = true;
    if (!inside) {
        if (idx >= 0 && idx < (int)clips.size()) ids.push_back(idx);
        return ids;
    }
    for (int i : selection)
        if (i >= 0 && i < (int)clips.size()) ids.push_back(i);
    return ids;
}

static void RetargetRamp(Clip& c, float span) {
    c.rampIn = ClampPlaySpeed(c.rampIn);
    c.rampPeak = ClampPlaySpeed(c.rampPeak);
    c.rampOut = ClampPlaySpeed(c.rampOut);
    if (c.rampAt < 0.08f) c.rampAt = 0.08f;
    if (c.rampAt > 0.92f) c.rampAt = 0.92f;
    float dur = c.duration > 0.001f ? c.duration : 0.001f;
    float avg = c.ramp ? (RampSpanTo(c, dur) / dur) : ClipRate(c);
    if (avg < 0.1f) avg = 0.1f;
    if (avg > 8.0f) avg = 8.0f;
    c.duration = std::max(0.1f, span / avg);
    if (c.ramp) c.speed = avg;
    shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
    if (player) player->lastPts = -1;
    ResetAudioSync();
#endif
}

static void ApplyRampShape(int idx, bool on, float inS, float peakS, float outS, float at) {
    std::vector<int> ids = RampTargets(idx);
    std::vector<float> spans;
    spans.reserve(ids.size());
    for (int id : ids) spans.push_back(std::max(0.05f, SourceSpan(clips[id])));
    for (size_t n = 0; n < ids.size(); n++) {
        Clip& t = clips[ids[n]];
        t.ramp = on;
        t.rampIn = inS;
        t.rampPeak = peakS;
        t.rampOut = outS;
        t.rampAt = at;
        RetargetRamp(t, spans[n]);
    }
}

void SplitSelected() {
    if (selectedClip < 0 || selectedClip >= (int)clips.size()) return;
    Clip& c = clips[selectedClip];
    float cut = currentTime;
    if (cut <= c.startTime + 0.05f || cut >= c.startTime + c.duration - 0.05f)
        cut = c.startTime + c.duration * 0.5f;
    float leftDur = cut - c.startTime;
    float rightDur = c.duration - leftDur;
    if (leftDur < 0.05f || rightDur < 0.05f) return;
    float walked = RampSpanTo(c, leftDur);
    float fullSpan = SourceSpan(c);
    float inS = 1.0f, peakS = 1.0f, outS = 1.0f, at = 0.5f;
    bool wasRamp = c.ramp;
    if (wasRamp) RampKnots(c, inS, peakS, outS, at);
    float cutS = wasRamp ? RampSpeedAt(c, leftDur) : ClipRate(c);
    float cutU = leftDur / std::max(0.001f, c.duration);
    EnsureEnvelope(c);
    float cutN = leftDur / c.duration;
    float gCut = EnvAtNorm(c, cutN);
    Clip right = c;
    right.startTime = cut;
    right.duration = rightDur;
    right.sourceOffset = c.reverse ? c.sourceOffset : c.sourceOffset + walked;
    if (c.reverse) c.sourceOffset = c.sourceOffset + std::max(0.0f, fullSpan - walked);
    right.fadeIn = false;
    right.fadeOut = c.fadeOut;
    c.fadeOut = false;
    right.opIn = 0;
    right.opOut = c.opOut;
    c.opOut = 0;
    right.volIn = 0;
    right.volOut = c.volOut;
    c.volOut = 0;
    c.duration = leftDur;
    if (wasRamp) {
        if (cutU <= at) {
            c.rampIn = inS;
            c.rampPeak = cutS;
            c.rampOut = cutS;
            c.rampAt = 0.92f;
            right.rampIn = cutS;
            right.rampPeak = peakS;
            right.rampOut = outS;
            float nat = (at - cutU) / std::max(0.001f, 1.0f - cutU);
            if (nat < 0.08f) nat = 0.08f;
            if (nat > 0.92f) nat = 0.92f;
            right.rampAt = nat;
        } else {
            float lat = at / std::max(0.001f, cutU);
            if (lat < 0.08f) lat = 0.08f;
            if (lat > 0.92f) lat = 0.92f;
            c.rampIn = inS;
            c.rampPeak = peakS;
            c.rampOut = cutS;
            c.rampAt = lat;
            right.rampIn = cutS;
            right.rampPeak = cutS;
            right.rampOut = outS;
            right.rampAt = 0.08f;
        }
    }
    if (c.opIn > c.duration) c.opIn = c.duration;
    if (c.volIn > c.duration) c.volIn = c.duration;
    if (right.opOut > right.duration) right.opOut = right.duration;
    if (right.volOut > right.duration) right.volOut = right.duration;
    std::vector<VolPoint> leftPts, rightPts;
    leftPts.push_back({0.0f, c.volume.front().gain});
    for (const auto& p : c.volume) {
        if (p.norm > 0.001f && p.norm < cutN - 0.001f)
            leftPts.push_back({p.norm / cutN, p.gain});
        else if (p.norm > cutN + 0.001f && p.norm < 0.999f)
            rightPts.push_back({(p.norm - cutN) / (1.0f - cutN), p.gain});
    }
    leftPts.push_back({1.0f, gCut});
    rightPts.insert(rightPts.begin(), {0.0f, gCut});
    rightPts.push_back({1.0f, c.volume.back().gain});
    c.volume = leftPts;
    right.volume = rightPts;
    c.fxOut.clear();
    c.fx.clear();
    right.fx.clear();
    clips.insert(clips.begin() + selectedClip + 1, right);
    for (int& s : selection) if (s > selectedClip) s++;
    shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
    ResetAudioSync();
#endif
}

void SplitBusAt(float cut) {
    int idx = -1;
    if (selectedBus >= 0 && selectedBus < (int)bus.size()) {
        const BusSegment& s = bus[selectedBus];
        if (cut > s.start + 0.05f && cut < s.start + s.duration - 0.05f) idx = selectedBus;
    }
    if (idx < 0) {
        for (int i = 0; i < (int)bus.size(); i++) {
            if (cut > bus[i].start + 0.05f && cut < bus[i].start + bus[i].duration - 0.05f) {
                idx = i;
                break;
            }
        }
    }
    if (idx < 0) return;
    float end = bus[idx].start + bus[idx].duration;
    float left = cut - bus[idx].start;
    float rightDur = end - cut;
    if (left < 0.05f || rightDur < 0.05f) return;
    BusSegment right = bus[idx];
    bus[idx].duration = left;
    right.start = cut;
    right.duration = rightDur;
    bus.insert(bus.begin() + idx + 1, right);
    selectedBus = idx + 1;
    selectedClip = -1;
    previewStatus = "Sub segment split";
}

HWND GetSDLWindowHandle(SDL_Window* window) {
#ifdef _WIN32
    SDL_SysWMinfo wmInfo;
    SDL_VERSION(&wmInfo.version);
    if (SDL_GetWindowWMInfo(window, &wmInfo)) return wmInfo.info.win.window;
#endif
    return NULL;
}

void AddMedia(const std::string& path);

void ImportFiles(HWND owner) {
#ifdef _WIN32
    std::vector<char> buf(65536, 0);
    OPENFILENAMEA ofn = {0};
    ofn.lStructSize = sizeof(OPENFILENAMEA);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = "Media\0*.mp4;*.mov;*.avi;*.mkv;*.webm;*.mp3;*.wav;*.aac;*.flac;*.m4a;*.ogg;*.jpg;*.jpeg;*.png;*.bmp;*.webp;*.gif\0All Files\0*.*\0";
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.lpstrTitle = "Import Media";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_ALLOWMULTISELECT;
    if (!GetOpenFileNameA(&ofn)) return;
    char* p = buf.data();
    std::string first = p;
    p += first.size() + 1;
    if (*p == 0) {
        AddMedia(first);
    } else {
        while (*p) {
            std::string name = p;
            AddMedia(first + "\\" + name);
            p += name.size() + 1;
        }
    }
#else
    (void)owner;
#endif
}

void BuildSolidPixels(int kind, std::vector<uint8_t>& px, int W, int H) {
    if (W < 2) W = 2;
    if (H < 2) H = 2;
    px.assign((size_t)W * (size_t)H * 4, 0);
    auto put = [&](int x, int y, unsigned char r, unsigned char g, unsigned char b, unsigned char a) {
        size_t i = ((size_t)y * (size_t)W + (size_t)x) * 4;
        px[i] = r; px[i + 1] = g; px[i + 2] = b; px[i + 3] = a;
    };
    if (kind == 1) {
        int bar = std::max(2, H * 12 / 100);
        for (int y = 0; y < H; y++) {
            bool stripe = y < bar || y >= H - bar;
            for (int x = 0; x < W; x++)
                put(x, y, 0, 0, 0, stripe ? 255 : 0);
        }
    } else if (kind == 3) {
        int bar = std::max(2, W * 12 / 100);
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) {
                bool stripe = x < bar || x >= W - bar;
                put(x, y, 0, 0, 0, stripe ? 255 : 0);
            }
    } else if (kind == 2) {
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) put(x, y, 0, 255, 0, 255);
    } else {
        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++) put(x, y, 0, 0, 0, 255);
    }
}

int SolidKindFromPath(const std::string& path) {
    if (path == "solid:bars") return 1;
    if (path == "solid:green") return 2;
    if (path == "solid:sides") return 3;
    if (path == "solid:black") return 0;
    return -1;
}

bool IsSolidPath(const std::string& path) { return SolidKindFromPath(path) >= 0; }
bool SolidHasAlpha(const std::string& path) { return path == "solid:bars" || path == "solid:sides"; }

static const char* kSolidId[] = {"solid:black", "solid:bars", "solid:green", "solid:sides"};
static const char* kSolidName[] = {"Black", "Letterbox", "Green", "Pillarbox"};

void EnsureSolidThumbs() {
    for (int k = 0; k < 4; k++) {
        if (gSolidTex[k]) continue;
        std::vector<uint8_t> px;
        BuildSolidPixels(k, px, 320, 180);
        glGenTextures(1, &gSolidTex[k]);
        glBindTexture(GL_TEXTURE_2D, gSolidTex[k]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 320, 180, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    }
}

static int EnsureSolidMedia(int kind) {
    if (kind < 0 || kind > 3) kind = 0;
    for (int i = 0; i < (int)media.size(); i++)
        if (media[i].path == kSolidId[kind]) return i;
    EnsureSolidThumbs();
    MediaItem m;
    m.path = kSolidId[kind];
    m.name = kSolidName[kind];
    m.type = "image";
    m.duration = 5.0f;
    m.aspect = 16.0f / 9.0f;
    m.thumb = gSolidTex[kind];
    m.thumbW = 320;
    m.thumbH = 180;
    media.push_back(m);
    return (int)media.size() - 1;
}

void AddMedia(const std::string& path) {
    if (path.empty()) return;
    MediaItem m;
    m.path = path;
    size_t pos = path.find_last_of("/\\");
    m.name = (pos == std::string::npos) ? path : path.substr(pos + 1);
    std::string lower = m.name;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    if (lower.find(".mp4") != std::string::npos || lower.find(".mov") != std::string::npos ||
        lower.find(".avi") != std::string::npos || lower.find(".mkv") != std::string::npos ||
        lower.find(".webm") != std::string::npos)
        m.type = "video";
    else if (lower.find(".mp3") != std::string::npos || lower.find(".wav") != std::string::npos ||
             lower.find(".aac") != std::string::npos || lower.find(".flac") != std::string::npos ||
             lower.find(".m4a") != std::string::npos || lower.find(".ogg") != std::string::npos)
        m.type = "audio";
    else
        m.type = "image";
#ifdef HAVE_FFMPEG
    m.duration = ProbeDuration(path);
    MakeThumbnail(m);
#else
    m.duration = (m.type == "image") ? 5.0f : 10.0f;
#endif
    media.push_back(m);
}

void DrawPlaceholder(ImDrawList* dl, ImVec2 p0, ImVec2 p1, const MediaItem& m) {
    ImU32 bg = (m.type == "video") ? IM_COL32(50, 90, 160, 255) :
               (m.type == "audio") ? IM_COL32(50, 130, 70, 255) : IM_COL32(120, 70, 140, 255);
    dl->AddRectFilled(p0, p1, bg, 4.0f);
    dl->AddRect(p0, p1, IM_COL32(180, 180, 180, 120), 4.0f);
    const char* icon = (m.type == "video") ? "VID" : (m.type == "audio") ? "AUD" : "IMG";
    ImVec2 ts = ImGui::CalcTextSize(icon);
    dl->AddText(ImVec2(p0.x + (p1.x - p0.x - ts.x) * 0.5f, p0.y + (p1.y - p0.y - ts.y) * 0.35f), IM_COL32(255, 255, 255, 230), icon);
}

static bool ParkLiveDecoder() {
#ifdef HAVE_FFMPEG
    if (!player || playingClip < 0 || playingClip >= (int)clips.size()) return false;
    if (!player->hasFrame || !(player->fmtCtx || player->still)) return false;
    const Clip& c = clips[playingClip];
    if (c.track >= 3) return false;
    if (currentTime < c.startTime || currentTime >= c.startTime + c.duration) return false;
    auto hold = [&](VideoPlayer*& slot, int& slotClip, int& slotMedia, float& slotShown) -> bool {
        if (slot == player) return false;
        if (slot && slotClip == playingClip && slot->hasFrame) {
            player->Close();
            playingClip = -1;
            playingMediaId = -1;
            playerFileId = -1;
            return true;
        }
        if (slot && slotClip >= 0 && (slot->fmtCtx || slot->hasFrame)) return false;
        if (slot) { slot->Close(); delete slot; }
        slot = player;
        player = new VideoPlayer();
        slotClip = playingClip;
        slotMedia = playingMediaId;
        slotShown = shownLocal;
        playingClip = -1;
        playingMediaId = -1;
        playerFileId = -1;
        return true;
    };
    if (hold(playerB, playingClipB, playingMediaIdB, shownLocalB)) return true;
    return hold(playerUnder, playingClipUnder, playingMediaIdUnder, shownLocalUnder);
#else
    return false;
#endif
}

void EnsurePlayerForClip(int clipIdx) {
#ifdef HAVE_FFMPEG
    if (clipIdx < 0 || clipIdx >= (int)clips.size()) return;
    int mid = clips[clipIdx].mediaId;
    if (mid < 0 || mid >= (int)media.size()) return;
    auto ready = [](VideoPlayer* p) {
        return p && p->hasFrame && (p->fmtCtx || p->still);
    };
    bool image = media[mid].type == "image";
    float mediaT = image ? 0.0f : ClipMediaAt(clips[clipIdx], ClipLocalTime(clipIdx, currentTime));
    if (mediaT < 0) mediaT = 0;
    if (clipIdx == playingClip && mid == playingMediaId && playerFileId == mid && ready(player)) return;
    auto takeSlot = [&](VideoPlayer*& slot, int& slotClip, int& slotMedia, float& slotShown) -> bool {
        if (!slot || slot == player || slotClip != clipIdx || slotMedia != mid) return false;
        if (!ready(slot)) return false;
        VideoPlayer* previous = player;
        player = slot;
        slot = previous;
        playingMediaId = mid;
        playingClip = clipIdx;
        playerFileId = mid;
        slotMedia = -1;
        slotClip = -1;
        slotShown = -1000.0f;
        shownLocal = (player->lastPts >= 0.0) ? (float)player->lastPts : mediaT;
        return true;
    };
    auto catchUp = [&](VideoPlayer* p) {
        if (!p || p->still || image) {
            shownLocal = mediaT;
            return;
        }
        if (isPlaying && gRam.Present(p, mid, mediaT)) {
            shownLocal = mediaT;
            return;
        }
        bool ahead = p->lastPts >= 0.0 && mediaT + 0.12f < (float)p->lastPts;
        bool behind = p->lastPts < 0.0 || (float)p->lastPts + 0.45f < mediaT;
        if (!p->hasFrame || ahead || behind) {
            if (p->lastPts < 0.0 || ahead || behind) p->Seek(mediaT);
            p->GrabFrame();
        }
        int guard = 0;
        int limit = behind ? 100 : 8;
        if (isPlaying) limit = 4;
        while (p->lastPts >= 0.0 && (float)p->lastPts + 0.0005f < mediaT && guard < limit) {
            if (!p->GrabFrame()) break;
            guard++;
        }
        shownLocal = p->lastPts >= 0.0 ? (float)p->lastPts : mediaT;
    };
    if (takeSlot(playerB, playingClipB, playingMediaIdB, shownLocalB)) {
        if (std::fabs(shownLocal - mediaT) > 0.20f) catchUp(player);
        return;
    }
    if (takeSlot(playerUnder, playingClipUnder, playingMediaIdUnder, shownLocalUnder)) {
        if (std::fabs(shownLocal - mediaT) > 0.20f) catchUp(player);
        return;
    }
    bool nextClose = playerNext && nextClipIdx == clipIdx && nextMediaId == mid && playerNext->fmtCtx && playerNext->hasFrame
        && playerNext->lastPts >= 0.0 && std::fabs((float)playerNext->lastPts - mediaT) <= 0.20f;
    auto adoptNext = [&]() {
        if (playingClip != clipIdx) ParkLiveDecoder();
        if (player && player != playerNext) { player->Close(); delete player; }
        player = playerNext;
        playerNext = nullptr;
        nextMediaId = -1;
        nextClipIdx = -1;
        playingClip = clipIdx;
        playingMediaId = mid;
        playerFileId = mid;
        shownLocal = player->lastPts >= 0.0 ? (float)player->lastPts : mediaT;
    };
    if (nextClose) {
        adoptNext();
        return;
    }
    if (!player) player = new VideoPlayer();
    if (!(playerFileId == mid && player->fmtCtx)) {
        if (playingClip != clipIdx) ParkLiveDecoder();
        if (gRam.Present(player, mid, mediaT)) {
            playingClip = clipIdx;
            playingMediaId = mid;
            playerFileId = mid;
            shownLocal = mediaT;
            return;
        }
    }
    if (playerNext && nextClipIdx == clipIdx && nextMediaId == mid && playerNext->hasFrame && (playerNext->fmtCtx || playerNext->still)) {
        adoptNext();
        if (std::fabs(shownLocal - mediaT) > 0.20f) catchUp(player);
        return;
    }
    if (mid == playingMediaId && playerFileId == mid && player->fmtCtx) {
        catchUp(player);
        playingClip = clipIdx;
        playingMediaId = mid;
        return;
    }
    if (playingClip != clipIdx) ParkLiveDecoder();
    bool bgLive = (playerB && playerB->hasFrame && playingClipB >= 0)
        || (playerUnder && playerUnder->hasFrame && playingClipUnder >= 0);
    if (isPlaying && bgLive && !image && !IsSolidPath(media[mid].path) && !gRam.Has(mid, mediaT)) {
        OverlayRequest(mid, media[mid].path, mediaT);
        if (OverlayPublish(player, mid, mediaT)) {
            playingClip = clipIdx;
            playingMediaId = mid;
            playerFileId = mid;
            shownLocal = player->lastPts >= 0.0 ? (float)player->lastPts : mediaT;
            previewStatus = "Live";
            return;
        }
        if (!OverlayFailed()) {
            previewStatus = "Opening...";
            return;
        }
    }
    previewStatus = "Opening...";
    shownLocal = -1000.0f;
    if (player->Open(media[mid].path)) {
        playingMediaId = mid;
        playingClip = clipIdx;
        playerFileId = mid;
        if (!player->still) player->Seek(mediaT);
        if (player->GrabFrame()) {
            int guard = 0;
            int walk = isPlaying ? 2 : 100;
            while (!image && !player->still && player->lastPts >= 0.0 && (float)player->lastPts + 0.0005f < mediaT && guard < walk) {
                if (!player->GrabFrame()) break;
                guard++;
            }
            char buf[64];
            snprintf(buf, sizeof(buf), "%s %dx%d", player->decName, player->width, player->height);
            previewStatus = buf;
            shownLocal = player->lastPts >= 0.0 ? (float)player->lastPts : mediaT;
        } else {
            previewStatus = player->lastError.empty() ? "Grab failed" : player->lastError;
        }
    } else {
        previewStatus = player->lastError.empty() ? "Open failed" : player->lastError;
    }
#else
    (void)clipIdx;
    previewStatus = "FFmpeg not linked";
#endif
}

static int NextVisibleClip(int currentTop, float from, float horizon, float& changeAt) {
    changeAt = -1.0f;
    int best = -1;
    float bestT = from + horizon + 1.0f;
    for (int i = 0; i < (int)clips.size(); i++) {
        if (clips[i].track >= 3) continue;
        float marks[2] = {clips[i].startTime, clips[i].startTime + clips[i].duration};
        for (int m = 0; m < 2; m++) {
            float t = marks[m];
            if (t < from + 0.03f || t > from + horizon || t > bestT + 0.0005f) continue;
            int plate = -1;
            int vis = TopPictureAt(t + 0.002f, plate);
            if (vis < 0 || vis == currentTop) continue;
            bestT = t;
            best = vis;
        }
    }
    if (best < 0) return -1;
    changeAt = bestT;
    return best;
}

void PrefetchUpcoming(int top) {
#ifdef HAVE_FFMPEG
    if (!isPlaying || draggingPlayhead || previewScrub) return;
    for (int i = 0; i < (int)clips.size(); i++) {
        int am = clips[i].mediaId;
        if (am < 0 || am >= (int)media.size()) continue;
        if (media[am].type == "image" || media[am].type == "audio") continue;
        float start = clips[i].startTime;
        if (start < currentTime - 0.2f || start > currentTime + 8.0f) continue;
        int ai = EnsureAudio(am);
        if (ai < 0 || ai >= (int)audioSrcs.size()) continue;
        if (audioSrcs[ai].nextTime >= 0 || audioSrcs[ai].failed || audioSrcs[ai].noAudio || audioSrcs[ai].atEnd) continue;
        int16_t junk[64];
        PullSamples(audioSrcs[ai], std::max(0.0f, clips[i].sourceOffset), 32, junk);
    }
    int ignored = -1;
    int nowTop = (top >= 0 && top < (int)clips.size()) ? top : TopPictureAt(currentTime, ignored);
    float changeAt = -1.0f;
    int best = NextVisibleClip(nowTop, currentTime, 8.0f, changeAt);
    if (best < 0) {
        if (playerNext && nextClipIdx >= 0) {
            playerNext->Close();
            nextMediaId = -1;
            nextClipIdx = -1;
        }
        return;
    }
    int mid = clips[best].mediaId;
    if (mid < 0 || mid >= (int)media.size()) return;
    if (media[mid].type == "audio" || IsSolidPath(media[mid].path)) return;
    if (playingClip == best || playingClipUnder == best || playingClipB == best) return;
    float end = clips[best].startTime + clips[best].duration;
    bool image = media[mid].type == "image";
    float cutWhen = changeAt;
    if (cutWhen < clips[best].startTime) cutWhen = clips[best].startTime;
    if (cutWhen > end) cutWhen = clips[best].startTime;
    float cutMedia = image ? 0.0f : ClipMediaAt(clips[best], ClipLocalTime(best, cutWhen));
    if (cutMedia < 0) cutMedia = 0;
    if (image ? gRam.Has(mid, 0.0f) : gRam.Has(mid, cutMedia)) return;
    if (!image && !IsSolidPath(media[mid].path) && changeAt > currentTime + 0.03f && changeAt < currentTime + 2.0f) {
        bool liveDec = player && (player->fmtCtx || player->still);
        if (liveDec || !player || !player->hasFrame)
            OverlayRequest(mid, media[mid].path, cutMedia);
    }
    if (mid == playingMediaId && playerFileId == mid && player && player->fmtCtx && nowTop >= 0
        && nowTop < (int)clips.size() && clips[nowTop].mediaId >= 0 && clips[nowTop].mediaId < (int)media.size()) {
        bool curImage = media[clips[nowTop].mediaId].type == "image";
        float curMedia = curImage ? 0.0f : ClipMediaAt(clips[nowTop], ClipLocalTime(nowTop, currentTime));
        float lead = std::max(0.0f, changeAt - currentTime);
        float curAtCut = curImage ? curMedia : ClipMediaAt(clips[nowTop], ClipLocalTime(nowTop, currentTime + lead));
        if (std::fabs(curAtCut - cutMedia) < 0.20f) return;
    }
    if (!playerNext) playerNext = new VideoPlayer();
    if (nextMediaId != mid || !(playerNext->fmtCtx || playerNext->still)) return;
    if (image || playerNext->still) {
        if (!playerNext->hasFrame) playerNext->GrabFrame();
        if (playerNext->hasFrame) nextClipIdx = best;
        return;
    }
    float park = cutMedia;
    bool ahead = playerNext->lastPts >= 0.0 && park + 0.12f < (float)playerNext->lastPts;
    if (playerNext->lastPts < 0.0 || ahead) {
        playerNext->Seek(park);
        playerNext->GrabFrame();
    }
    int guard = 0;
    while (playerNext->lastPts >= 0.0 && (float)playerNext->lastPts + 0.03f < park && guard < 3) {
        if (!playerNext->GrabFrame()) break;
        guard++;
    }
    if (playerNext->hasFrame) nextClipIdx = best;
#else
    (void)top;
#endif
}

void ReleaseSidePlayer() {
#ifdef HAVE_FFMPEG
    if (playerB && (playerB->fmtCtx || playerB->hasFrame)) playerB->Close();
    playingMediaIdB = -1;
    playingClipB = -1;
    shownLocalB = -1000.0f;
#endif
}

void ReleaseUnder() {
#ifdef HAVE_FFMPEG
    if (playerUnder && (playerUnder->fmtCtx || playerUnder->hasFrame)) playerUnder->Close();
    playingMediaIdUnder = -1;
    playingClipUnder = -1;
    shownLocalUnder = -1000.0f;
#endif
}

static void SyncBackground(int top, int plate, int drive) {
#ifdef HAVE_FFMPEG
    int bg[2] = {-1, -1};
    int nb = 0;
    int partner = fxOther;
    bool gaps = FrontLeavesGaps(top, partner, plate, drive, currentTime, bg, nb);
    bgShowN = 0;
    bgShow[0] = bgShow[1] = -1;
    if (!gaps) {
        if (fxOther < 0) ReleaseSidePlayer();
        ReleaseUnder();
        return;
    }
    bgShowN = nb;
    bgShow[0] = bg[0];
    bgShow[1] = nb > 1 ? bg[1] : -1;
    if (fxOther < 0) {
        SyncSide(bg[nb - 1], currentTime);
        if (nb >= 2) SyncUnder(bg[0], currentTime);
        else ReleaseUnder();
    } else {
        SyncUnder(bg[nb - 1], currentTime);
    }
#else
    (void)top; (void)plate; (void)drive;
    bgShowN = 0;
#endif
}

void SyncGreen() {
#ifdef HAVE_FFMPEG
    gsDrawClip = FindGsClip(currentTime);
    if (gsDrawClip < 0) return;
    int mid = clips[gsDrawClip].mediaId;
    if (mid < 0 || mid >= (int)media.size()) { gsDrawClip = -1; return; }
    if (!playerGS) playerGS = new VideoPlayer();
    bool image = media[mid].type == "image";
    float mediaT = image ? 0.0f : ClipMediaAt(clips[gsDrawClip], ClipLocalTime(gsDrawClip, currentTime));
    if (gRam.Present(playerGS, mid, mediaT)) {
        playingGsMedia = mid;
        playingGsClip = gsDrawClip;
        return;
    }
    if (playingGsClip != gsDrawClip || playingGsMedia != mid || !playerGS->fmtCtx) {
        if (!playerGS->Open(media[mid].path)) { gsDrawClip = -1; return; }
        playingGsMedia = mid;
        playingGsClip = gsDrawClip;
    }
    if (media[mid].type == "image") {
        if (!playerGS->hasFrame) {
            if (!playerGS->GrabFrame()) {
                playerGS->Seek(0);
                playerGS->GrabFrame();
            }
        }
        return;
    }
    bool ahead = playerGS->lastPts >= 0.0 && mediaT + 0.12f < (float)playerGS->lastPts;
    if (playerGS->lastPts < 0.0 || ahead) {
        playerGS->Seek(std::max(0.0f, mediaT));
        playerGS->GrabFrame();
    }
    int limit = ((float)playerGS->lastPts + 0.08f < mediaT) ? 120 : 2;
    int guard = 0;
    while (playerGS->lastPts >= 0.0 && (float)playerGS->lastPts + 0.0005f < mediaT && guard < limit) {
        if (!playerGS->GrabFrame()) break;
        guard++;
    }
#else
    gsDrawClip = -1;
#endif
}

static void SyncExtraGreens() {
#ifdef HAVE_FFMPEG
    for (int s = 0; s < 5; s++) {
        if (s >= gExtraGs) { gsMoreDraw[s] = -1; continue; }
        int hit = FindGsOnTrack(kExtraGs0 + s, currentTime);
        gsMoreDraw[s] = hit;
        if (hit < 0) continue;
        int mid = clips[hit].mediaId;
        if (mid < 0 || mid >= (int)media.size()) { gsMoreDraw[s] = -1; continue; }
        if (!gsMore[s]) gsMore[s] = new VideoPlayer();
        VideoPlayer* pl = gsMore[s];
        bool image = media[mid].type == "image";
        float mediaT = image ? 0.0f : ClipMediaAt(clips[hit], ClipLocalTime(hit, currentTime));
        if (gRam.Present(pl, mid, mediaT)) {
            gsMoreMedia[s] = mid;
            gsMoreClip[s] = hit;
            continue;
        }
        if (gsMoreClip[s] != hit || gsMoreMedia[s] != mid || !pl->fmtCtx) {
            if (!pl->Open(media[mid].path)) { gsMoreDraw[s] = -1; continue; }
            gsMoreMedia[s] = mid;
            gsMoreClip[s] = hit;
        }
        if (image) {
            if (!pl->hasFrame) {
                if (!pl->GrabFrame()) {
                    pl->Seek(0);
                    pl->GrabFrame();
                }
            }
            continue;
        }
        bool ahead = pl->lastPts >= 0.0 && mediaT + 0.12f < (float)pl->lastPts;
        if (pl->lastPts < 0.0 || ahead) {
            pl->Seek(std::max(0.0f, mediaT));
            pl->GrabFrame();
        }
        int limit = ((float)pl->lastPts + 0.08f < mediaT) ? 120 : 2;
        int guard = 0;
        while (pl->lastPts >= 0.0 && (float)pl->lastPts + 0.0005f < mediaT && guard < limit) {
            if (!pl->GrabFrame()) break;
            guard++;
        }
    }
#else
    for (int s = 0; s < 5; s++) gsMoreDraw[s] = -1;
#endif
}

void ApplyTrim(int idx, float mouseX) {
    if (idx < 0 || idx >= (int)clips.size()) return;
    Clip& c = clips[idx];
    bool image = c.mediaId >= 0 && c.mediaId < (int)media.size() && media[c.mediaId].type == "image";
    float srcDur = image ? 100000.0f : ((c.mediaId >= 0 && c.mediaId < (int)media.size()) ? media[c.mediaId].duration : SourceSpan(c));
    float speed = ClipAvgSpeed(c);
    float dt = (mouseX - trimAnchorX) / pixelsPerSecond;
    if (!image && c.reverse) {
        if (trimSide == 1) {
            float high = trimOrigOffset + trimOrigDur * speed;
            if (high > srcDur) high = srcDur;
            float nd = trimOrigDur + dt;
            float maxD = high / speed;
            if (maxD < 0.1f) maxD = 0.1f;
            if (nd < 0.1f) nd = 0.1f;
            if (nd > maxD) nd = maxD;
            float end = SnapTime(idx, trimOrigStart + nd);
            nd = end - trimOrigStart;
            if (nd < 0.1f) nd = 0.1f;
            if (nd > maxD) nd = maxD;
            c.duration = nd;
            c.sourceOffset = high - nd * speed;
            if (c.sourceOffset < 0.0f) c.sourceOffset = 0.0f;
            c.startTime = trimOrigStart;
        } else {
            float nstart = trimOrigStart + dt;
            float ndur = trimOrigDur - dt;
            float maxD = (srcDur - trimOrigOffset) / speed;
            if (maxD < 0.1f) maxD = 0.1f;
            if (nstart < 0.0f) {
                ndur -= -nstart;
                nstart = 0.0f;
            }
            if (ndur < 0.1f) ndur = 0.1f;
            if (ndur > maxD) ndur = maxD;
            float snapped = SnapTime(idx, nstart);
            float applied = snapped - trimOrigStart;
            nstart = snapped;
            ndur = trimOrigDur - applied;
            if (nstart < 0.0f) nstart = 0.0f;
            if (ndur < 0.1f) ndur = 0.1f;
            if (ndur > maxD) ndur = maxD;
            c.startTime = nstart;
            c.sourceOffset = trimOrigOffset;
            c.duration = ndur;
        }
        auto clampFade = [&](float& v) {
            if (v < 0) v = 0;
            if (v > c.duration) v = c.duration;
        };
        clampFade(c.opIn);
        clampFade(c.opOut);
        clampFade(c.volIn);
        clampFade(c.volOut);
        return;
    }
    if (trimSide == 1) {
        float nd = trimOrigDur + dt;
        float maxD = image ? 100000.0f : (srcDur - trimOrigOffset) / speed;
        if (nd < 0.1f) nd = 0.1f;
        if (nd > maxD) nd = maxD;
        float end = SnapTime(idx, trimOrigStart + nd);
        nd = end - trimOrigStart;
        if (nd < 0.1f) nd = 0.1f;
        if (nd > maxD) nd = maxD;
        c.duration = nd;
        c.sourceOffset = image ? 0.0f : trimOrigOffset;
        c.startTime = trimOrigStart;
    } else {
        float nstart = trimOrigStart + dt;
        float noff = image ? 0.0f : trimOrigOffset + dt * speed;
        float ndur = trimOrigDur - dt;
        if (nstart < 0) {
            float back = -nstart;
            nstart = 0;
            if (!image) noff -= back * speed;
            ndur -= back;
        }
        if (!image && noff < 0) {
            float back = -noff / speed;
            noff = 0;
            nstart -= back;
            ndur += back;
            if (nstart < 0) nstart = 0;
        }
        if (ndur < 0.1f) ndur = 0.1f;
        if (!image && noff + ndur * speed > srcDur) ndur = std::max(0.1f, (srcDur - noff) / speed);
        float snapped = SnapTime(idx, nstart);
        float applied = snapped - trimOrigStart;
        nstart = snapped;
        if (!image) noff = trimOrigOffset + applied * speed;
        ndur = trimOrigDur - applied;
        if (!image && noff < 0) { ndur += (-noff) / speed; noff = 0; }
        if (nstart < 0) nstart = 0;
        if (ndur < 0.1f) ndur = 0.1f;
        if (!image && noff + ndur * speed > srcDur) ndur = std::max(0.1f, (srcDur - noff) / speed);
        c.startTime = nstart;
        c.sourceOffset = image ? 0.0f : noff;
        c.duration = ndur;
    }
    auto clampFade = [&](float& v) {
        if (v < 0) v = 0;
        if (v > c.duration) v = c.duration;
    };
    clampFade(c.opIn);
    clampFade(c.opOut);
    clampFade(c.volIn);
    clampFade(c.volOut);
}

void ExportDims(int aspect, int res, int& w, int& h) {
    if (res == 5) {
        if (aspect == 1 || aspect == 4) { w = 768; h = 1376; }
        else if (aspect == 2) { w = 768; h = 768; }
        else { w = 1376; h = 768; }
        return;
    }
    const int heights[] = {720, 1080, 1440, 2160, 4320};
    const int widths169[] = {1280, 1920, 2560, 3840, 7680};
    if (res < 0) res = 0;
    if (res > 4) res = 4;
    if (aspect < 0) aspect = 0;
    if (aspect > 4) aspect = 4;
    int H = heights[res];
    int W = widths169[res];
    if (aspect == 0) { w = W; h = H; }
    else if (aspect == 1) { w = H; h = W; }
    else if (aspect == 2) { w = H; h = H; }
    else if (aspect == 4) { h = W; w = (W * 3 / 4) & ~1; }
    else { h = H; w = (H * 4 / 3) & ~1; }
    w &= ~1;
    h &= ~1;
    if (w < 2) w = 2;
    if (h < 2) h = 2;
}

static std::string SrtClock(float t) {
    if (t < 0) t = 0;
    int ms = (int)std::lround(t * 1000.0f);
    int s = ms / 1000;
    ms %= 1000;
    int m = s / 60;
    s %= 60;
    int h = m / 60;
    m %= 60;
    char b[32];
    snprintf(b, sizeof(b), "%02d:%02d:%02d,%03d", h, m, s, ms);
    return b;
}

static std::string SwapExt(const std::string& path, const char* ext) {
    size_t slash = path.find_last_of("\\/");
    size_t dot = path.find_last_of('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash)) return path + ext;
    return path.substr(0, dot) + ext;
}

static bool WriteSrt(const std::string& path) {
    std::vector<int> order(subs.size());
    for (int i = 0; i < (int)subs.size(); i++) order[i] = i;
    std::sort(order.begin(), order.end(), [](int a, int b) { return subs[a].start < subs[b].start; });
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    fwrite("\xEF\xBB\xBF", 1, 3, f);
    int n = 1;
    for (int idx : order) {
        const Subtitle& s = subs[idx];
        if (s.text.empty()) continue;
        float a = std::max(0.0f, s.start);
        float b = a + std::max(0.2f, s.duration);
        fprintf(f, "%d\n%s --> %s\n%s\n\n", n++, SrtClock(a).c_str(), SrtClock(b).c_str(), s.text.c_str());
    }
    fclose(f);
    return n > 1;
}

std::string SaveDialog(HWND owner, const char* filter, const char* defExt, const char* title) {
#ifdef _WIN32
    char buf[4096] = {0};
    OPENFILENAMEA ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = sizeof(buf);
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_PATHMUSTEXIST;
    ofn.lpstrDefExt = defExt;
    ofn.lpstrTitle = title;
    if (GetSaveFileNameA(&ofn)) return buf;
#else
    (void)owner; (void)filter; (void)defExt; (void)title;
#endif
    return {};
}

std::string OpenDialog(HWND owner, const char* filter, const char* title) {
#ifdef _WIN32
    char buf[4096] = {0};
    OPENFILENAMEA ofn = {0};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = sizeof(buf);
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_NOCHANGEDIR;
    ofn.lpstrTitle = title;
    if (GetOpenFileNameA(&ofn)) return buf;
#else
    (void)owner; (void)filter; (void)title;
#endif
    return {};
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n < 1) return L"";
    std::wstring w((size_t)n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

static std::string WideToUtf8(const wchar_t* w) {
    if (!w || !w[0]) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (n < 2) return {};
    std::string s((size_t)n - 1, 0);
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}

static const std::wstring& LookRootW() {
    static std::wstring root;
    static int ready = 0;
    if (!ready) {
        ready = 1;
        wchar_t home[MAX_PATH] = {};
        DWORD n = GetEnvironmentVariableW(L"USERPROFILE", home, MAX_PATH);
        root = (n > 0 && n < MAX_PATH) ? std::wstring(home) : L".";
        root += L"\\DaniWorldsStudio";
        CreateDirectoryW(root.c_str(), nullptr);
        root += L"\\Looks";
        CreateDirectoryW(root.c_str(), nullptr);
    }
    return root;
}

static std::wstring LookDirW(const char* kind) {
    std::wstring d = LookRootW() + L"\\" + Utf8ToWide(kind ? kind : "look");
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

static std::string CleanLookName(const char* in) {
    std::string o;
    if (!in) return o;
    for (const unsigned char* p = (const unsigned char*)in; *p && o.size() < 48; ++p) {
        if (*p < 32) continue;
        if (*p == '\\' || *p == '/' || *p == ':' || *p == '*' || *p == '?' || *p == '"' || *p == '<' || *p == '>' || *p == '|') continue;
        o.push_back((char)*p);
    }
    size_t a = 0;
    while (a < o.size() && (o[a] == ' ' || o[a] == '.')) a++;
    size_t b = o.size();
    while (b > a && (o[b - 1] == ' ' || o[b - 1] == '.')) b--;
    return o.substr(a, b - a);
}

struct LookBin {
    const char* kind;
    std::vector<std::string> names;
    char typed[64];
    int chars;
    bool arm;
};

static LookBin gLooks[] = {
    {"grade", {}, {}, 0, false},
    {"xform", {}, {}, 0, false},
    {"gs", {}, {}, 0, false},
    {"audio", {}, {}, 0, false},
    {"style", {}, {}, 0, false},
    {"overlay", {}, {}, 0, false},
};

static LookBin* LookBinFor(const char* kind) {
    for (auto& b : gLooks) if (strcmp(b.kind, kind) == 0) return &b;
    return &gLooks[0];
}

static void RefreshLookBin(LookBin& bin) {
    bin.names.clear();
    std::wstring pat = LookDirW(bin.kind) + L"\\*.dlook";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::string name = WideToUtf8(fd.cFileName);
        if (name.size() > 6 && name.compare(name.size() - 6, 6, ".dlook") == 0)
            name.resize(name.size() - 6);
        if (!name.empty()) bin.names.push_back(name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(bin.names.begin(), bin.names.end());
}

static void RefreshAllLooks() {
    for (auto& b : gLooks) RefreshLookBin(b);
}

static unsigned char gTitleFav[160];

static std::wstring TitleFavPath() {
    return LookRootW() + L"\\title-favorites.txt";
}

static bool TitleFavOn(int kind) {
    return kind >= 0 && kind < kTitleKinds && kind < 160 && gTitleFav[kind] != 0;
}

static void LoadTitleFav() {
    memset(gTitleFav, 0, sizeof(gTitleFav));
    FILE* f = _wfopen(TitleFavPath().c_str(), L"rb");
    if (!f) return;
    int k = 0;
    while (fscanf(f, "%d", &k) == 1) {
        if (k >= 0 && k < kTitleKinds && k < 160) gTitleFav[k] = 1;
    }
    fclose(f);
}

static void SaveTitleFav() {
    FILE* f = _wfopen(TitleFavPath().c_str(), L"wb");
    if (!f) return;
    for (int i = 0; i < kTitleKinds && i < 160; i++)
        if (gTitleFav[i]) fprintf(f, "%d\n", i);
    fclose(f);
}

static void ToggleTitleFav(int kind) {
    if (kind < 0 || kind >= kTitleKinds || kind >= 160) return;
    gTitleFav[kind] = gTitleFav[kind] ? 0 : 1;
    SaveTitleFav();
}

static void DrawFavStar(ImDrawList* dl, ImVec2 c, float r, bool on) {
    if (!dl) return;
    ImVec2 pts[10];
    for (int i = 0; i < 10; i++) {
        float ang = -1.5707963f + (float)i * (3.14159265f / 5.0f);
        float rad = (i % 2 == 0) ? r : r * 0.42f;
        pts[i] = ImVec2(c.x + std::cos(ang) * rad, c.y + std::sin(ang) * rad);
    }
    ImU32 col = on ? IM_COL32(255, 210, 70, 255) : IM_COL32(255, 255, 255, 230);
    if (on) {
        for (int i = 0; i < 10; i++)
            dl->AddTriangleFilled(c, pts[i], pts[(i + 1) % 10], col);
    } else {
        dl->AddPolyline(pts, 10, col, ImDrawFlags_Closed, 1.6f);
    }
}

static std::string LookFilePath(const char* kind, const std::string& name) {
    std::wstring w = LookDirW(kind) + L"\\" + Utf8ToWide(name) + L".dlook";
    return WideToUtf8(w.c_str());
}

static FILE* LookCreate(const std::string& path, const char* kind) {
    FILE* f = _wfopen(Utf8ToWide(path).c_str(), L"wb");
    if (!f) return nullptr;
    fprintf(f, "DWSLOOK %s\n", kind);
    return f;
}

static bool LookOpen(const std::string& path, const char* kind, FILE*& f) {
    f = _wfopen(Utf8ToWide(path).c_str(), L"rb");
    if (!f) return false;
    char tag[32] = {};
    char got[32] = {};
    if (fscanf(f, "%31s %31s", tag, got) != 2 || strcmp(tag, "DWSLOOK") != 0 || strcmp(got, kind) != 0) {
        fclose(f);
        f = nullptr;
        return false;
    }
    return true;
}

static bool TakeF(FILE* f, const char* key, float& v) {
    char k[32];
    float x = 0;
    if (fscanf(f, "%31s %f", k, &x) != 2) return false;
    if (strcmp(k, key) != 0) return false;
    v = x;
    return true;
}

static bool TakeI(FILE* f, const char* key, int& v) {
    char k[32];
    int x = 0;
    if (fscanf(f, "%31s %d", k, &x) != 2) return false;
    if (strcmp(k, key) != 0) return false;
    v = x;
    return true;
}

static float LimRange(float v, float a, float b) {
    if (v < a) return a;
    if (v > b) return b;
    return v;
}

static bool WriteGradeLook(const std::string& path, const BusSegment& s) {
    FILE* f = LookCreate(path, "grade");
    if (!f) return false;
    fprintf(f, "light %.5f\ncontrast %.5f\nwarm %.5f\ntint %.5f\nsat %.5f\nshadow %.5f\ngrain %.5f\nsharp %.5f\n",
            s.lightness, s.contrast, s.warmth, s.tint, s.saturation, s.shadow, s.grain, s.sharpen);
    fclose(f);
    return true;
}

static bool ReadGradeLook(const std::string& path, BusSegment& s) {
    FILE* f = nullptr;
    if (!LookOpen(path, "grade", f)) return false;
    float light, contrast, warm, tint, sat, shadow, grain, sharp;
    bool ok = TakeF(f, "light", light) && TakeF(f, "contrast", contrast) && TakeF(f, "warm", warm)
        && TakeF(f, "tint", tint) && TakeF(f, "sat", sat) && TakeF(f, "shadow", shadow)
        && TakeF(f, "grain", grain) && TakeF(f, "sharp", sharp);
    fclose(f);
    if (!ok) return false;
    s.lightness = Lim11(light);
    s.contrast = Lim11(contrast);
    s.warmth = Lim11(warm);
    s.tint = Lim11(tint);
    s.saturation = Lim11(sat);
    s.shadow = Lim11(shadow);
    s.grain = Clamp01(grain);
    s.sharpen = Clamp01(sharp);
    return true;
}

static void StoreClipGrade(Clip& c, const BusSegment& s) {
    c.gradeLight = s.lightness;
    c.gradeContrast = s.contrast;
    c.gradeWarm = s.warmth;
    c.gradeTint = s.tint;
    c.gradeSat = s.saturation;
    c.gradeShadow = s.shadow;
    c.gradeGrain = s.grain;
    c.gradeSharp = s.sharpen;
}

static bool WriteXformLook(const std::string& path, const Clip& c) {
    FILE* f = LookCreate(path, "xform");
    if (!f) return false;
    fprintf(f, "x %.5f\ny %.5f\nsize %.5f\naspect %.5f\nrot %.5f\nshade %.5f\nthick %.5f\n",
            c.gsX, c.gsY, c.gsScale, c.gsAspect, c.gsRot, c.gsShade, c.gsShadeSize);
    fclose(f);
    return true;
}

static bool ReadXformLook(const std::string& path, Clip& c) {
    FILE* f = nullptr;
    if (!LookOpen(path, "xform", f)) return false;
    float x, y, size, aspect, rot;
    bool ok = TakeF(f, "x", x) && TakeF(f, "y", y) && TakeF(f, "size", size) && TakeF(f, "aspect", aspect) && TakeF(f, "rot", rot);
    if (!ok) { fclose(f); return false; }
    c.gsX = LimRange(x, -2.0f, 2.0f);
    c.gsY = LimRange(y, -2.0f, 2.0f);
    c.gsScale = LimRange(size, 0.05f, 4.0f);
    c.gsAspect = LimRange(aspect, 0.25f, 4.0f);
    c.gsRot = LimRange(rot, -180.0f, 180.0f);
    c.gsFit = 2;
    c.gsShade = 0.0f;
    c.gsShadeSize = 22.0f;
    float shade = 0.0f, thick = 22.0f;
    if (TakeF(f, "shade", shade)) c.gsShade = Clamp01(shade);
    if (TakeF(f, "thick", thick)) c.gsShadeSize = LimRange(thick, 0.0f, 80.0f);
    fclose(f);
    return true;
}

static bool WriteGsLook(const std::string& path, const Clip& c) {
    FILE* f = LookCreate(path, "gs");
    if (!f) return false;
    fprintf(f, "x %.5f\ny %.5f\nsize %.5f\naspect %.5f\nrot %.5f\nsim %.5f\nsoft %.5f\nspill %.5f\nopacity %.5f\nshade %.5f\nthick %.5f\n",
            c.gsX, c.gsY, c.gsScale, c.gsAspect, c.gsRot, c.keySim, c.keySoft, c.keySpill, c.gsOpacity, c.gsShade, c.gsShadeSize);
    fclose(f);
    return true;
}

static bool ReadGsLook(const std::string& path, Clip& c) {
    FILE* f = nullptr;
    if (!LookOpen(path, "gs", f)) return false;
    float x, y, size, aspect, rot, sim, soft, spill, opacity;
    bool ok = TakeF(f, "x", x) && TakeF(f, "y", y) && TakeF(f, "size", size) && TakeF(f, "aspect", aspect)
        && TakeF(f, "rot", rot) && TakeF(f, "sim", sim) && TakeF(f, "soft", soft) && TakeF(f, "spill", spill)
        && TakeF(f, "opacity", opacity);
    if (!ok) { fclose(f); return false; }
    c.gsX = LimRange(x, -2.0f, 2.0f);
    c.gsY = LimRange(y, -2.0f, 2.0f);
    c.gsScale = LimRange(size, 0.05f, 4.0f);
    c.gsAspect = LimRange(aspect, 0.25f, 4.0f);
    c.gsRot = LimRange(rot, -180.0f, 180.0f);
    c.keySim = LimRange(sim, -0.5f, 1.0f);
    c.keySoft = Clamp01(soft);
    c.keySpill = Clamp01(spill);
    c.gsOpacity = Clamp01(opacity);
    c.gsFit = 2;
    c.gsShade = 0.0f;
    c.gsShadeSize = 22.0f;
    float shade = 0.0f, thick = 22.0f;
    if (TakeF(f, "shade", shade)) c.gsShade = Clamp01(shade);
    if (TakeF(f, "thick", thick)) c.gsShadeSize = LimRange(thick, 0.0f, 80.0f);
    fclose(f);
    return true;
}

static bool WriteAudioLook(const std::string& path, const Clip& c) {
    FILE* f = LookCreate(path, "audio");
    if (!f) return false;
    fprintf(f, "eq %d\n", c.eqOn ? 1 : 0);
    for (int i = 0; i < 8; i++) fprintf(f, "g%d %.5f\n", i, c.eqGain[i]);
    fprintf(f, "reverb %d\ntime %.5f\ndelay %d\ntempo %.5f\n", c.reverbOn ? 1 : 0, c.reverbTime, c.delayOn ? 1 : 0, c.delayTempo);
    fclose(f);
    return true;
}

static bool ReadAudioLook(const std::string& path, Clip& c) {
    FILE* f = nullptr;
    if (!LookOpen(path, "audio", f)) return false;
    int eq = 0, reverb = 0, delay = 0;
    float g[8], time = 0, tempo = 0;
    bool ok = TakeI(f, "eq", eq);
    for (int i = 0; ok && i < 8; i++) {
        char key[8];
        snprintf(key, sizeof(key), "g%d", i);
        ok = TakeF(f, key, g[i]);
    }
    ok = ok && TakeI(f, "reverb", reverb) && TakeF(f, "time", time) && TakeI(f, "delay", delay) && TakeF(f, "tempo", tempo);
    fclose(f);
    if (!ok) return false;
    c.eqOn = eq != 0;
    for (int i = 0; i < 8; i++) c.eqGain[i] = LimRange(g[i], -12.0f, 12.0f);
    c.reverbOn = reverb != 0;
    c.reverbTime = LimRange(time, 0.2f, 5.0f);
    c.delayOn = delay != 0;
    c.delayTempo = LimRange(tempo, 40.0f, 240.0f);
    c.fx.clear();
    return true;
}

static bool WriteStyleLook(const std::string& path, const SubStyle& s) {
    FILE* f = LookCreate(path, "style");
    if (!f) return false;
    fprintf(f, "tr %.5f\ntg %.5f\ntb %.5f\nborder %d\npx %.5f\ner %.5f\neg %.5f\neb %.5f\nbgon %d\nbr %.5f\nbg %.5f\nbb %.5f\nalpha %.5f\nscale %.5f\n",
            s.text[0], s.text[1], s.text[2], s.border ? 1 : 0, s.borderPx,
            s.edge[0], s.edge[1], s.edge[2], s.background ? 1 : 0,
            s.bg[0], s.bg[1], s.bg[2], s.bgAlpha, s.fontScale);
    fclose(f);
    return true;
}

static bool ReadStyleLook(const std::string& path, SubStyle& s) {
    FILE* f = nullptr;
    if (!LookOpen(path, "style", f)) return false;
    float tr, tg, tb, px, er, eg, eb, br, bg, bb, alpha, scale;
    int border = 0, bgon = 0;
    bool ok = TakeF(f, "tr", tr) && TakeF(f, "tg", tg) && TakeF(f, "tb", tb) && TakeI(f, "border", border)
        && TakeF(f, "px", px) && TakeF(f, "er", er) && TakeF(f, "eg", eg) && TakeF(f, "eb", eb)
        && TakeI(f, "bgon", bgon) && TakeF(f, "br", br) && TakeF(f, "bg", bg) && TakeF(f, "bb", bb)
        && TakeF(f, "alpha", alpha) && TakeF(f, "scale", scale);
    fclose(f);
    if (!ok) return false;
    s.text[0] = Clamp01(tr); s.text[1] = Clamp01(tg); s.text[2] = Clamp01(tb);
    s.border = border != 0;
    s.borderPx = LimRange(px, 0.0f, 6.0f);
    s.edge[0] = Clamp01(er); s.edge[1] = Clamp01(eg); s.edge[2] = Clamp01(eb);
    s.background = bgon != 0;
    s.bg[0] = Clamp01(br); s.bg[1] = Clamp01(bg); s.bg[2] = Clamp01(bb);
    s.bgAlpha = Clamp01(alpha);
    s.fontScale = LimRange(scale, 0.4f, 2.5f);
    return true;
}

static bool WriteFxLook(const std::string& path, const OverlayFx& o) {
    FILE* f = LookCreate(path, "overlay");
    if (!f) return false;
    fprintf(f, "kind %d\nx %.5f\ny %.5f\nsize %.5f\nrot %.5f\nopacity %.5f\namount %.5f\ndir %d\nk0 %.5f\nk1 %.5f\nk2 %.5f\nk3 %.5f\n",
            o.kind, o.x, o.y, o.scale, o.rot, o.opacity, o.amount, o.dir < 0 ? -1 : 1,
            o.knob[0], o.knob[1], o.knob[2], o.knob[3]);
    fclose(f);
    return true;
}

static bool ReadFxLook(const std::string& path, OverlayFx& o) {
    FILE* f = nullptr;
    if (!LookOpen(path, "overlay", f)) return false;
    int kind = 0, dir = 1;
    float x, y, size, rot, opacity, amount;
    bool ok = TakeI(f, "kind", kind) && TakeF(f, "x", x) && TakeF(f, "y", y) && TakeF(f, "size", size)
        && TakeF(f, "rot", rot) && TakeF(f, "opacity", opacity) && TakeF(f, "amount", amount) && TakeI(f, "dir", dir);
    float k0 = 0, k1 = 0, k2 = 0, k3 = 0;
    bool gotK = ok && TakeF(f, "k0", k0) && TakeF(f, "k1", k1) && TakeF(f, "k2", k2) && TakeF(f, "k3", k3);
    fclose(f);
    if (!ok || kind < 0 || kind >= OverlayKindCount()) return false;
    o.kind = kind;
    o.x = LimRange(x, -1.0f, 1.0f);
    o.y = LimRange(y, -1.0f, 1.0f);
    o.scale = LimRange(size, 0.15f, 4.0f);
    o.rot = LimRange(rot, -180.0f, 180.0f);
    o.opacity = Clamp01(opacity);
    o.amount = Clamp01(amount);
    o.dir = dir < 0 ? -1 : 1;
    if (gotK) {
        o.knob[0] = Clamp01(k0);
        o.knob[1] = Clamp01(k1);
        o.knob[2] = Clamp01(k2);
        o.knob[3] = Clamp01(k3);
    } else if (kind == 26) {
        o.knob[0] = 0.55f;
        o.knob[1] = 0.35f;
        o.knob[2] = o.knob[3] = 0;
    } else if (kind == 27) {
        o.knob[0] = 0.0f;
        o.knob[1] = 0.20f;
        o.knob[2] = 0.65f;
        o.knob[3] = 1.0f;
    } else if (kind == 28) {
        o.knob[0] = 0.45f;
        o.knob[1] = o.knob[2] = o.knob[3] = 0;
    }
    return true;
}

static char gFxKindKey[40][8];
static LookBin gFxLooks[40];
static int gFxReady = 0;
static int gFxScan = -2;

static LookBin& FxBin(int kind) {
    if (!gFxReady) {
        for (int i = 0; i < 40; i++) {
            snprintf(gFxKindKey[i], sizeof(gFxKindKey[i]), "fx%d", i);
            gFxLooks[i].kind = gFxKindKey[i];
        }
        gFxReady = 1;
    }
    if (kind < 0) kind = 0;
    if (kind >= 40) kind = 39;
    return gFxLooks[kind];
}

static bool LookExists(const std::string& path) {
    FILE* f = _wfopen(Utf8ToWide(path).c_str(), L"rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static int OverlayLookKind(const std::string& path) {
    FILE* f = nullptr;
    if (!LookOpen(path, "overlay", f)) return -1;
    int kind = -1;
    if (!TakeI(f, "kind", kind)) kind = -1;
    fclose(f);
    return kind;
}

static std::string FxSavePath(int kind, const std::string& name) {
    return LookFilePath(FxBin(kind).kind, name);
}

static std::string FxLookPath(int kind, const std::string& name) {
    std::string neu = FxSavePath(kind, name);
    if (LookExists(neu)) return neu;
    return LookFilePath("overlay", name);
}

static void RefreshFxBin(int kind) {
    LookBin& bin = FxBin(kind);
    RefreshLookBin(bin);
    std::wstring pat = LookDirW("overlay") + L"\\*.dlook";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::string name = WideToUtf8(fd.cFileName);
        if (name.size() > 6 && name.compare(name.size() - 6, 6, ".dlook") == 0)
            name.resize(name.size() - 6);
        if (name.empty()) continue;
        bool have = false;
        for (const std::string& n : bin.names) if (n == name) have = true;
        if (have) continue;
        if (OverlayLookKind(LookFilePath("overlay", name)) == kind)
            bin.names.push_back(name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(bin.names.begin(), bin.names.end());
}

static int LookNameCallback(ImGuiInputTextCallbackData* data) {
    if (data->EventFlag != ImGuiInputTextFlags_CallbackAlways) return 0;
    LookBin* bin = (LookBin*)data->UserData;
    if (!bin) return 0;
    std::string s(data->Buf, (size_t)data->BufTextLen);
    bool heb = HasHebrew(s);
    if (heb && bin->arm) {
        data->CursorPos = 0;
        data->SelectionStart = 0;
        data->SelectionEnd = 0;
        bin->arm = false;
    }
    if (heb && data->BufTextLen > bin->chars) {
        data->CursorPos = 0;
        data->SelectionStart = 0;
        data->SelectionEnd = 0;
    }
    if (heb && ImGui::IsKeyPressed(ImGuiKey_Backspace) && data->CursorPos == 0 && data->BufTextLen > 0) {
        int n = Utf8CharLen(data->Buf);
        if (n > data->BufTextLen) n = data->BufTextLen;
        data->DeleteChars(0, n);
    }
    bin->chars = data->BufTextLen;
    return 0;
}

template <typename SaveFn, typename LoadFn>
static void RunLook(const char* kind, SaveFn save, LoadFn load) {
    LookBin* bin = LookBinFor(kind);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Name");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(128.0f);
    ImGui::InputText("##lookname", bin->typed, sizeof(bin->typed), ImGuiInputTextFlags_CallbackAlways, LookNameCallback, bin);
    ImGui::SameLine();
    if (ImGui::Button("SAVE")) {
        std::string visual = bin->typed;
        std::string logical = HasHebrew(visual) ? ReverseUtf8(visual) : visual;
        std::string name = CleanLookName(logical.c_str());
        if (name.empty()) previewStatus = "Type a name";
        else {
            std::string path = LookFilePath(kind, name);
            previewStatus = save(path) ? "Look saved" : "Could not save look";
            RefreshLookBin(*bin);
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Saves under your Windows profile");
    ImGui::TextUnformatted("LOAD");
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.26f, 0.34f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.34f, 0.50f, 0.74f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.26f, 0.42f, 0.64f, 1.0f));
    if (bin->names.empty()) {
        ImGui::TextUnformatted("Nothing saved yet");
    } else {
        int idx = 0;
        int shownN = (int)bin->names.size();
        bool scroll = shownN > 6;
        if (scroll) ImGui::BeginChild("##savedlooks", ImVec2(260.0f, 6.0f * ImGui::GetFrameHeightWithSpacing() + 4.0f), false);
        for (const std::string& name : bin->names) {
            std::string shown = HasHebrew(name) ? ReverseUtf8(name) : name;
            ImGui::PushID(idx++);
            if (ImGui::Button(shown.c_str(), ImVec2(248.0f, 0.0f))) {
                snprintf(bin->typed, sizeof(bin->typed), "%s", shown.c_str());
                bin->chars = (int)strlen(bin->typed);
                bin->arm = HasHebrew(shown);
                previewStatus = load(LookFilePath(kind, name)) ? "Look loaded" : "Could not load look";
            }
            ImGui::PopID();
        }
        if (scroll) ImGui::EndChild();
    }
    ImGui::PopStyleColor(4);
}

static void RunFxLook(OverlayFx& o) {
    int kind = o.kind;
    if (kind < 0 || kind >= OverlayKindCount()) kind = 0;
    if (gFxScan != kind) {
        RefreshFxBin(kind);
        gFxScan = kind;
    }
    LookBin& bin = FxBin(kind);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Name");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(128.0f);
    ImGui::InputText("##lookname", bin.typed, sizeof(bin.typed), ImGuiInputTextFlags_CallbackAlways, LookNameCallback, &bin);
    ImGui::SameLine();
    if (ImGui::Button("SAVE")) {
        std::string visual = bin.typed;
        std::string logical = HasHebrew(visual) ? ReverseUtf8(visual) : visual;
        std::string name = CleanLookName(logical.c_str());
        if (name.empty()) previewStatus = "Type a name";
        else {
            previewStatus = WriteFxLook(FxSavePath(kind, name), o) ? "Look saved" : "Could not save look";
            RefreshFxBin(kind);
            gFxScan = kind;
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Saves under your Windows profile");
    ImGui::TextUnformatted("LOAD");
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.22f, 0.26f, 0.34f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.34f, 0.50f, 0.74f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.26f, 0.42f, 0.64f, 1.0f));
    if (bin.names.empty()) {
        ImGui::TextUnformatted("Nothing saved yet");
    } else {
        int idx = 0;
        int shownN = (int)bin.names.size();
        bool scroll = shownN > 6;
        if (scroll) ImGui::BeginChild("##savedlooks", ImVec2(260.0f, 6.0f * ImGui::GetFrameHeightWithSpacing() + 4.0f), false);
        for (const std::string& name : bin.names) {
            std::string shown = HasHebrew(name) ? ReverseUtf8(name) : name;
            ImGui::PushID(idx++);
            if (ImGui::Button(shown.c_str(), ImVec2(248.0f, 0.0f))) {
                snprintf(bin.typed, sizeof(bin.typed), "%s", shown.c_str());
                bin.chars = (int)strlen(bin.typed);
                bin.arm = HasHebrew(shown);
                int keep = o.kind;
                bool ok = ReadFxLook(FxLookPath(kind, name), o);
                o.kind = keep;
                previewStatus = ok ? "Look loaded" : "Could not load look";
            }
            ImGui::PopID();
        }
        if (scroll) ImGui::EndChild();
    }
    ImGui::PopStyleColor(4);
}

static void CloseExtraGsPlayers() {
#ifdef HAVE_FFMPEG
    for (int s = 0; s < 5; s++) {
        if (gsMore[s]) gsMore[s]->Close();
        gsMoreClip[s] = -1;
        gsMoreMedia[s] = -1;
        gsMoreDraw[s] = -1;
    }
#endif
}

void ClearProject() {
    gExtraAudio = 0;
    gExtraGs = 0;
    gExtraFx = 0;
    for (auto& m : media) {
        if (m.thumb) { glDeleteTextures(1, &m.thumb); m.thumb = 0; }
    }
    media.clear();
    clips.clear();
    bus.clear();
    subs.clear();
    titles.clear();
    asrOn = false;
    AsrClose();
    selectedClip = -1;
    selectedBus = -1;
    selectedSub = -1;
    selectedTitle = -1;
    titleEditorOpen = false;
    titleEditId = -1;
    subSelection.clear();
    marqueeLive = false;
    marqueeKind = 0;
    editingSub = -1;
    subEditorOpen = false;
    subStyleOpen = false;
    gsPanelOpen = false;
    gsPanelClip = -1;
    selection.clear();
    draggingClip = -1;
    trimmingClip = -1;
    dragVolClip = -1;
    contextClip = -1;
    fxEdit = -1;
    mediaMenuIndex = -1;
    mediaSel.clear();
    floatMedia = -1;
    floatMediaOpen = false;
    libPlayId = -1;
    OverlayClear();
    colorOpen = false;
    ovPanelOpen = false;
    clipFxOpen = false;
    clipFxClip = -1;
    maskOpen = false;
    rampOpen = false;
    rampClip = -1;
    maskClip = -1;
    maskDrag = 0;
    draggingOv = -1;
    trimmingOv = -1;
    currentTime = 0;
    shownLocal = -1000.0f;
    masterGain = 1.0f;
    masterRawL = 0.0f;
    masterRawR = 0.0f;
    repeatOn = false;
#ifdef HAVE_FFMPEG
    SetPlaying(false);
    for (auto& a : audioSrcs) CloseAudioSrc(a);
    audioSrcs.clear();
    if (player) player->Close();
    if (playerB) playerB->Close();
    if (playerUnder) playerUnder->Close();
    if (playerNext) playerNext->Close();
    if (playerGS) playerGS->Close();
    CloseExtraGsPlayers();
    if (playerLib) playerLib->Close();
    gRam.Clear();
    libPlayId = -1;
    playingMediaId = -1;
    playingClip = -1;
    playerFileId = -1;
    playingMediaIdB = -1;
    playingClipB = -1;
    playingMediaIdUnder = -1;
    playingClipUnder = -1;
    playingGsClip = -1;
    playingGsMedia = -1;
    nextMediaId = -1;
    nextClipIdx = -1;
#else
    isPlaying = false;
#endif
}

void RemoveMedia(int id) {
    if (id < 0 || id >= (int)media.size()) return;
    if (media[id].thumb && !IsSolidPath(media[id].path)) {
        glDeleteTextures(1, &media[id].thumb);
    }
    media[id].thumb = 0;
    for (int i = (int)clips.size() - 1; i >= 0; --i) {
        if (clips[i].mediaId == id) clips.erase(clips.begin() + i);
        else if (clips[i].mediaId > id) clips[i].mediaId--;
    }
    media.erase(media.begin() + id);
    selectedClip = -1;
    selection.clear();
    draggingClip = -1;
    trimmingClip = -1;
    dragVolClip = -1;
    contextClip = -1;
    fxEdit = -1;
    mediaMenuIndex = -1;
    shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
    for (auto& a : audioSrcs) CloseAudioSrc(a);
    audioSrcs.clear();
    if (player) player->Close();
    if (playerB) playerB->Close();
    if (playerUnder) playerUnder->Close();
    if (playerNext) playerNext->Close();
    if (playerGS) playerGS->Close();
    CloseExtraGsPlayers();
    if (playerLib) playerLib->Close();
    gRam.Forget(id);
    libPlayId = -1;
    playingMediaId = -1;
    playingClip = -1;
    playerFileId = -1;
    playingMediaIdB = -1;
    playingClipB = -1;
    playingMediaIdUnder = -1;
    playingClipUnder = -1;
    playingGsClip = -1;
    playingGsMedia = -1;
    nextMediaId = -1;
    nextClipIdx = -1;
    ResetAudioSync();
#endif
}

void DeleteSelectedMedia() {
    std::vector<int> ids = mediaSel;
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    for (int k = (int)ids.size() - 1; k >= 0; --k) {
        int id = ids[k];
        if (id < 0 || id >= (int)media.size()) continue;
        if (floatMedia == id) { floatMediaOpen = false; floatMedia = -1; libPlayId = -1; }
        else if (floatMedia > id) floatMedia--;
        RemoveMedia(id);
    }
    mediaSel.clear();
}

float TimelineEnd() {
    float end = 0.0f;
    for (const auto& c : clips) {
        float e = c.startTime + c.duration;
        if (c.reverbOn) e += std::min(5.0f, c.reverbTime);
        if (c.delayOn) e += 180.0f / std::max(40.0f, c.delayTempo);
        end = std::max(end, e);
    }
    return end;
}

void StopIfFinished() {
    if (!isPlaying || draggingPlayhead || previewScrub) return;
    float end = TimelineEnd();
    if (clips.empty() || currentTime < end - 0.02f) return;
    if (repeatOn) {
        currentTime = 0;
        shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
        ResetAudioSync();
        if (player) player->lastPts = -1;
        if (playerB) playerB->lastPts = -1;
        if (playerGS) playerGS->lastPts = -1;
        for (int s = 0; s < 5; s++) if (gsMore[s]) gsMore[s]->lastPts = -1;
        if (playerNext) playerNext->lastPts = -1;
#endif
        return;
    }
#ifdef HAVE_FFMPEG
    SetPlaying(false);
#else
    isPlaying = false;
#endif
    if (currentTime > end) currentTime = end;
    shownLocal = -1000.0f;
}

bool SaveProject(const std::string& path) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return false;
    fprintf(f, "DWP1\n");
    fprintf(f, "time %.6f\n", currentTime);
    fprintf(f, "snap %d\n", snapEnabled ? 1 : 0);
    fprintf(f, "repeat %d\n", repeatOn ? 1 : 0);
    fprintf(f, "pps %.3f\n", pixelsPerSecond);
    fprintf(f, "master %.4f\n", masterGain);
    fprintf(f, "aspect %d\n", exAspect);
    fprintf(f, "CH %d %d %d\n", gExtraAudio, gExtraGs, gExtraFx);
    for (const auto& m : media) {
        std::string p = m.path;
        for (char& ch : p) if (ch == '\n' || ch == '\r') ch = ' ';
        fprintf(f, "M %s %.6f %.6f\n%s\n", m.type.c_str(), m.duration, m.aspect, p.c_str());
    }
    for (const auto& c : clips) {
        fprintf(f, "C %d %.6f %.6f %.6f %.6f %d %d %d %d %d\n",
                c.mediaId, c.startTime, c.duration, c.sourceOffset, c.speed,
                c.fadeIn ? 1 : 0, c.fadeOut ? 1 : 0, c.track, (int)c.volume.size(), c.reverse ? 1 : 0);
        for (const auto& v : c.volume)
            fprintf(f, "V %.6f %.6f\n", v.norm, v.gain);
        fprintf(f, "R %.4f %.4f %.4f %.4f\n", c.opIn, c.opOut, c.volIn, c.volOut);
        fprintf(f, "F %d %d %d %.4f %.4f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f\n",
                c.eqOn ? 1 : 0, c.reverbOn ? 1 : 0, c.delayOn ? 1 : 0, c.reverbTime, c.delayTempo,
                c.eqGain[0], c.eqGain[1], c.eqGain[2], c.eqGain[3],
                c.eqGain[4], c.eqGain[5], c.eqGain[6], c.eqGain[7]);
        fprintf(f, "E %s %.4f\n", c.fxOut.empty() ? "-" : c.fxOut.c_str(), c.fxDur);
        fprintf(f, "K %.3f %.3f %.3f %.3f %.3f %.3f %d %.3f %.3f %.2f %d %.3f %.1f\n",
                c.keySim, c.keySoft, c.keySpill, c.gsX, c.gsY, c.gsScale, c.muted ? 1 : 0, c.gsOpacity, c.gsAspect, c.gsRot, c.gsFit,
                c.gsShade, c.gsShadeSize);
        fprintf(f, "G %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f\n",
                c.gradeLight, c.gradeContrast, c.gradeWarm, c.gradeTint, c.gradeSat, c.gradeShadow, c.gradeGrain, c.gradeSharp);
        fprintf(f, "SR %d %.4f %.4f %.4f %.4f\n", c.ramp ? 1 : 0, c.rampIn, c.rampPeak, c.rampOut, c.rampAt);
        if (c.anim >= 0)
            fprintf(f, "A %d %d %.3f %d %.3f %.3f 1 %.3f %.3f %d\n", c.anim, c.animDir, c.animSpeed, c.animOut, c.animZoom, c.animSpin, c.animOpacity, c.animZoom0, c.animIn);
        for (const OverlayFx& o : c.picFx) {
            fprintf(f, "Q %d %.4f %.4f %.4f %.4f %.4f %.3f %d %.4f %.4f %.4f %.4f\n",
                    o.kind, o.x, o.y, o.scale, o.rot, o.opacity, o.amount, o.dir < 0 ? -1 : 1,
                    o.knob[0], o.knob[1], o.knob[2], o.knob[3]);
        }
        for (const ClipMask& m : c.masks) {
            fprintf(f, "W %d %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n",
                    m.kind, m.x, m.y, m.size, m.aspect, m.feather, m.blur, m.border, m.borderOp);
        }
    }
    for (const auto& b : bus) {
        fprintf(f, "B %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f\n",
                b.start, b.duration, b.lightness, b.contrast, b.warmth, b.tint,
                b.saturation, b.shadow, b.grain, b.sharpen);
    }
    for (const auto& o : gOverlays) {
        fprintf(f, "O %d %.4f %.4f %.3f %.3f %.3f %.2f %.3f %.3f %d %d\n",
                o.kind, o.start, o.duration, o.x, o.y, o.scale, o.rot, o.opacity, o.amount, o.dir < 0 ? -1 : 1, o.lane);
        if (o.kind == 26 || o.kind == 27 || o.kind == 28)
            fprintf(f, "N %.4f %.4f %.4f %.4f\n", o.knob[0], o.knob[1], o.knob[2], o.knob[3]);
        for (int ch = 0; ch < 7; ch++) {
            if (o.holdOn[ch]) fprintf(f, "H %d %.5f\n", ch, o.hold[ch]);
            for (const auto& k : o.anim[ch]) fprintf(f, "P %d %.4f %.5f\n", ch, k.t, k.v);
        }
    }
    fprintf(f, "Y %.3f %.3f %.3f %d %.2f %.3f %.3f %.3f %.3f %.3f %.3f %d\n",
            subStyle.text[0], subStyle.text[1], subStyle.text[2], subStyle.border ? 1 : 0, subStyle.borderPx,
            subStyle.edge[0], subStyle.edge[1], subStyle.edge[2],
            subStyle.bg[0], subStyle.bg[1], subStyle.bg[2], subStyle.background ? 1 : 0);
    fprintf(f, "Z %.3f %.3f\n", subStyle.bgAlpha, subStyle.fontScale);
    for (const auto& s : subs) {
        std::string t = s.text;
        for (char& ch : t) if (ch == '\n' || ch == '\r') ch = ' ';
        fprintf(f, "U %.4f %.4f %s\n", s.start, s.duration, t.c_str());
    }
    for (const auto& card : titles) {
        std::string a = card.text;
        std::string b = card.sub;
        for (char& ch : a) if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
        for (char& ch : b) if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
        fprintf(f, "T %d %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f %d %d %s\t%s\t%.3f",
            card.kind, card.start, card.duration, card.x, card.y,
            card.fill[0], card.fill[1], card.fill[2], card.edge[0], card.edge[1], card.edge[2],
            card.edgeAmt, card.shade, card.face, card.scriptLine, a.c_str(), b.c_str(), card.typeScale);
        if (card.anim >= 0)
            fprintf(f, "\t%d %d %.3f %d %.3f %.3f 1 %.3f %.3f %d", card.anim, card.animDir, card.animSpeed, card.animOut, card.animZoom, card.animSpin, card.animOpacity, card.animZoom0, card.animIn);
        if (std::fabs(card.rot) > 0.05f)
            fprintf(f, "\tR%.2f", card.rot);
        if (std::fabs(card.shadeThick - 1.0f) > 0.02f)
            fprintf(f, "\tS%.2f", card.shadeThick);
        fputc('\n', f);
    }
    fclose(f);
    return true;
}

struct EditSnap {
    struct M {
        std::string path, name, type;
        float duration = 5.0f;
        float aspect = 16.0f / 9.0f;
    };
    std::vector<M> media;
    std::vector<Clip> clips;
    std::vector<BusSegment> bus;
    std::vector<Subtitle> subs;
    std::vector<TitleCard> titles;
    SubStyle style;
    std::vector<OverlayFx> overlays;
    int aspect = 0;
    int extraAudio = 0;
    int extraGs = 0;
    int extraFx = 0;
};

static Clip ClipWithoutFx(const Clip& s) {
    Clip d;
    d.mediaId = s.mediaId;
    d.startTime = s.startTime;
    d.duration = s.duration;
    d.sourceOffset = s.sourceOffset;
    d.speed = s.speed;
    d.reverse = s.reverse;
    d.ramp = s.ramp;
    d.rampIn = s.rampIn;
    d.rampPeak = s.rampPeak;
    d.rampOut = s.rampOut;
    d.rampAt = s.rampAt;
    d.fadeIn = s.fadeIn;
    d.fadeOut = s.fadeOut;
    d.opIn = s.opIn;
    d.opOut = s.opOut;
    d.volIn = s.volIn;
    d.volOut = s.volOut;
    d.audioOpen = s.audioOpen;
    d.track = s.track;
    d.volume = s.volume;
    d.eqOn = s.eqOn;
    memcpy(d.eqGain, s.eqGain, sizeof(d.eqGain));
    d.reverbOn = s.reverbOn;
    d.reverbTime = s.reverbTime;
    d.delayOn = s.delayOn;
    d.delayTempo = s.delayTempo;
    d.fxOut = s.fxOut;
    d.fxDur = s.fxDur;
    d.keySim = s.keySim;
    d.keySoft = s.keySoft;
    d.keySpill = s.keySpill;
    d.gsX = s.gsX;
    d.gsY = s.gsY;
    d.gsScale = s.gsScale;
    d.gsAspect = s.gsAspect;
    d.gsRot = s.gsRot;
    d.gsOpacity = s.gsOpacity;
    d.gsFit = s.gsFit;
    d.gsShade = s.gsShade;
    d.gsShadeSize = s.gsShadeSize;
    d.muted = s.muted;
    d.gradeLight = s.gradeLight;
    d.gradeContrast = s.gradeContrast;
    d.gradeWarm = s.gradeWarm;
    d.gradeTint = s.gradeTint;
    d.gradeSat = s.gradeSat;
    d.gradeShadow = s.gradeShadow;
    d.gradeGrain = s.gradeGrain;
    d.gradeSharp = s.gradeSharp;
    d.anim = s.anim;
    d.animDir = s.animDir;
    d.animSpeed = s.animSpeed;
    d.animOut = s.animOut;
    d.animZoom = s.animZoom;
    d.animSpin = s.animSpin;
    d.animOpacity = s.animOpacity;
    d.animZoom0 = s.animZoom0;
    d.animIn = s.animIn;
    d.picFx = s.picFx;
    d.masks = s.masks;
    return d;
}

static EditSnap CaptureEdit() {
    EditSnap e;
    e.aspect = exAspect;
    e.extraAudio = gExtraAudio;
    e.extraGs = gExtraGs;
    e.extraFx = gExtraFx;
    e.style = subStyle;
    e.bus = bus;
    e.subs = subs;
    e.titles = titles;
    e.overlays = gOverlays;
    for (const auto& m : media) {
        EditSnap::M x;
        x.path = m.path;
        x.name = m.name;
        x.type = m.type;
        x.duration = m.duration;
        x.aspect = m.aspect;
        e.media.push_back(x);
    }
    for (const auto& c : clips) e.clips.push_back(ClipWithoutFx(c));
    return e;
}

static std::string EditSignature(const EditSnap& e) {
    std::ostringstream o;
    o.setf(std::ios::fixed);
    o.precision(4);
    o << e.aspect << '\t' << e.extraAudio << '\t' << e.extraGs << '\t' << e.extraFx << '\n' << e.media.size() << '\n';
    for (const auto& m : e.media)
        o << m.type << '\t' << m.duration << '\t' << m.aspect << '\t' << m.path << '\n';
    o << e.clips.size() << '\n';
    for (const auto& c : e.clips) {
        o << c.mediaId << '\t' << c.startTime << '\t' << c.duration << '\t' << c.sourceOffset << '\t'
          << c.speed << '\t' << (c.reverse ? 1 : 0) << '\t' << (c.ramp ? 1 : 0) << '\t'
          << c.rampIn << '\t' << c.rampPeak << '\t' << c.rampOut << '\t' << c.rampAt << '\t'
          << c.fadeIn << c.fadeOut << '\t' << c.opIn << '\t' << c.opOut << '\t'
          << c.volIn << '\t' << c.volOut << '\t' << c.track << '\t' << c.muted << '\t'
          << c.fxOut << '\t' << c.fxDur << '\t'
          << c.keySim << '\t' << c.keySoft << '\t' << c.keySpill << '\t'
          << c.gsX << '\t' << c.gsY << '\t' << c.gsScale << '\t' << c.gsAspect << '\t' << c.gsRot << '\t' << c.gsOpacity << '\t' << c.gsFit << '\t'
          << c.gsShade << '\t' << c.gsShadeSize << '\t'
          << c.gradeLight << '\t' << c.gradeContrast << '\t' << c.gradeWarm << '\t' << c.gradeTint << '\t'
          << c.gradeSat << '\t' << c.gradeShadow << '\t' << c.gradeGrain << '\t' << c.gradeSharp << '\t'
          << c.anim << '\t' << c.animDir << '\t' << c.animSpeed << '\t' << c.animOut << '\t' << c.animZoom << '\t' << c.animSpin << '\t' << c.animOpacity << '\t' << c.animZoom0 << '\t' << c.animIn << '\t'
          << c.eqOn << c.reverbOn << c.delayOn << '\t' << c.reverbTime << '\t' << c.delayTempo;
        for (float g : c.eqGain) o << '\t' << g;
        o << '\t' << c.volume.size();
        for (const auto& v : c.volume) o << '\t' << v.norm << '\t' << v.gain;
        o << '\n';
    }
    o << e.bus.size() << '\n';
    for (const auto& b : e.bus)
        o << b.start << '\t' << b.duration << '\t' << b.lightness << '\t' << b.contrast << '\t' << b.warmth << '\t'
          << b.tint << '\t' << b.saturation << '\t' << b.shadow << '\t' << b.grain << '\t' << b.sharpen << '\n';
    o << e.style.text[0] << '\t' << e.style.text[1] << '\t' << e.style.text[2] << '\t' << e.style.border << '\t'
      << e.style.borderPx << '\t' << e.style.edge[0] << '\t' << e.style.edge[1] << '\t' << e.style.edge[2] << '\t'
      << e.style.background << '\t' << e.style.bg[0] << '\t' << e.style.bg[1] << '\t' << e.style.bg[2] << '\t'
      << e.style.bgAlpha << '\t' << e.style.fontScale << '\n';
    o << e.subs.size() << '\n';
    for (const auto& s : e.subs) o << s.start << '\t' << s.duration << '\t' << s.text << '\n';
    o << e.titles.size() << '\n';
    for (const auto& card : e.titles)
        o << card.kind << '\t' << card.start << '\t' << card.duration << '\t' << card.x << '\t' << card.y << '\t'
          << card.text << '\t' << card.sub << '\t'
          << card.fill[0] << '\t' << card.fill[1] << '\t' << card.fill[2] << '\t'
          << card.edge[0] << '\t' << card.edge[1] << '\t' << card.edge[2] << '\t'
          << card.edgeAmt << '\t' << card.shade << '\t' << card.face << '\t' << card.scriptLine << '\t'
          << card.typeScale << '\t' << card.rot << '\t' << card.shadeThick << '\t' << card.anim << '\t' << card.animDir << '\t' << card.animSpeed << '\t'
          << card.animOut << '\t' << card.animZoom << '\t' << card.animSpin << '\t' << card.animOpacity << '\t' << card.animZoom0 << '\t' << card.animIn << '\n';
    o << e.overlays.size() << '\n';
    for (const auto& fx : e.overlays) {
        o << fx.kind << '\t' << fx.start << '\t' << fx.duration << '\t' << fx.x << '\t' << fx.y << '\t'
          << fx.scale << '\t' << fx.rot << '\t' << fx.opacity << '\t' << fx.amount << '\t' << fx.dir << '\t' << fx.rec << '\t' << fx.lane;
        for (int ch = 0; ch < 7; ch++) {
            o << '\t' << fx.holdOn[ch] << '\t' << fx.hold[ch] << '\t' << fx.anim[ch].size();
            for (const auto& k : fx.anim[ch]) o << '\t' << k.t << '\t' << k.v;
        }
        o << '\n';
    }
    return o.str();
}

static std::deque<EditSnap> undoStack;
static EditSnap undoBaseline;
static std::string undoBaselineSig;
static bool undoReady = false;
static bool undoGesture = false;
static int undoRequest = 0;

static void ApplyEdit(const EditSnap& e) {
    bool sameMedia = e.media.size() == media.size();
    if (sameMedia) {
        for (size_t i = 0; i < e.media.size(); i++) {
            if (e.media[i].path != media[i].path || e.media[i].type != media[i].type) sameMedia = false;
        }
    }
    if (!sameMedia) {
        std::vector<int> steal(e.media.size(), -1);
        std::vector<char> used(media.size(), 0);
        for (size_t i = 0; i < e.media.size(); i++) {
            for (size_t j = 0; j < media.size(); j++) {
                if (!used[j] && media[j].path == e.media[i].path) {
                    steal[i] = (int)j;
                    used[j] = 1;
                    break;
                }
            }
        }
        std::vector<MediaItem> next;
        next.reserve(e.media.size());
        for (size_t i = 0; i < e.media.size(); i++) {
            MediaItem m;
            if (steal[i] >= 0) {
                m = media[steal[i]];
                media[steal[i]].thumb = 0;
            }
            m.path = e.media[i].path;
            m.name = e.media[i].name;
            m.type = e.media[i].type;
            m.duration = e.media[i].duration;
            m.aspect = e.media[i].aspect;
            if (!m.thumb) MakeThumbnail(m);
            next.push_back(m);
        }
        for (auto& m : media) {
            if (m.thumb) glDeleteTextures(1, &m.thumb);
        }
        media.swap(next);
        mediaSel.clear();
        floatMedia = -1;
        floatMediaOpen = false;
#ifdef HAVE_FFMPEG
        for (auto& a : audioSrcs) CloseAudioSrc(a);
        audioSrcs.clear();
        if (player) player->Close();
        if (playerB) playerB->Close();
        if (playerUnder) playerUnder->Close();
        if (playerNext) playerNext->Close();
        if (playerGS) playerGS->Close();
    CloseExtraGsPlayers();
        if (playerLib) playerLib->Close();
        gRam.Clear();
        libPlayId = -1;
        playingMediaId = -1;
        playingClip = -1;
        playerFileId = -1;
        playingMediaIdB = -1;
        playingClipB = -1;
        playingMediaIdUnder = -1;
        playingClipUnder = -1;
        playingGsClip = -1;
        playingGsMedia = -1;
        nextMediaId = -1;
        nextClipIdx = -1;
        ResetAudioSync();
#endif
    }
    clips.clear();
    for (const auto& c : e.clips) clips.push_back(ClipWithoutFx(c));
    bus = e.bus;
    subs = e.subs;
    titles = e.titles;
    subStyle = e.style;
    gOverlays = e.overlays;
    exAspect = e.aspect;
    gExtraAudio = e.extraAudio;
    gExtraGs = e.extraGs;
    gExtraFx = e.extraFx;
    if (gExtraAudio < 0) gExtraAudio = 0;
    if (gExtraAudio > 5) gExtraAudio = 5;
    if (gExtraGs < 0) gExtraGs = 0;
    if (gExtraGs > 5) gExtraGs = 5;
    if (gExtraFx < 0) gExtraFx = 0;
    if (gExtraFx > 5) gExtraFx = 5;
    if (selectedClip >= (int)clips.size()) selectedClip = -1;
    selection.erase(std::remove_if(selection.begin(), selection.end(), [](int i) { return i < 0 || i >= (int)clips.size(); }), selection.end());
    if (selectedBus >= (int)bus.size()) selectedBus = -1;
    if (contextBus >= (int)bus.size()) contextBus = -1;
    if (selectedSub >= (int)subs.size()) selectedSub = -1;
    if (selectedTitle < 0 || selectedTitle >= (int)titles.size()) {
        selectedTitle = -1;
        titleEditorOpen = false;
        titleEditId = -1;
    }
    subSelection.erase(std::remove_if(subSelection.begin(), subSelection.end(), [](int i) { return i < 0 || i >= (int)subs.size(); }), subSelection.end());
    if (editingSub < 0 || editingSub >= (int)subs.size()) {
        editingSub = -1;
        subEditorOpen = false;
    } else if (subEditorOpen) {
        LoadSubEditor(subs[editingSub].text);
    }
    if (gOverlaySel >= (int)gOverlays.size()) gOverlaySel = -1;
    if (ovPanel < 0 || ovPanel >= (int)gOverlays.size()) {
        ovPanel = -1;
        ovPanelOpen = false;
    }
    if (clipFxClip < 0 || clipFxClip >= (int)clips.size()) {
        clipFxClip = -1;
        clipFxOpen = false;
    }
    draggingClip = -1;
    trimmingClip = -1;
    dragVolClip = -1;
    draggingOv = -1;
    trimmingOv = -1;
    contextClip = -1;
    shownLocal = -1000.0f;
    ImGui::ClearActiveID();
}

static void NoteUndoBaseline() {
    undoBaseline = CaptureEdit();
    undoBaselineSig = EditSignature(undoBaseline);
    undoReady = true;
    undoGesture = false;
}

static void UndoTick() {
    if (asrOn || gExport.active) return;
    EditSnap now = CaptureEdit();
    std::string sig = EditSignature(now);
    if (!undoReady) {
        undoBaseline = std::move(now);
        undoBaselineSig = std::move(sig);
        undoReady = true;
        return;
    }
    bool hot = ImGui::IsAnyItemActive() || ImGui::IsMouseDown(0) || ImGui::IsMouseDown(1);
    if (hot) {
        if (!undoGesture && sig != undoBaselineSig) undoGesture = true;
        return;
    }
    if (sig != undoBaselineSig) {
        undoStack.push_back(std::move(undoBaseline));
        while (undoStack.size() > 20) undoStack.pop_front();
        undoBaseline = std::move(now);
        undoBaselineSig = std::move(sig);
    }
    undoGesture = false;
}

static void PerformUndo() {
    if (undoGesture) {
        EditSnap now = CaptureEdit();
        if (EditSignature(now) != undoBaselineSig) {
            ApplyEdit(undoBaseline);
            NoteUndoBaseline();
            previewStatus = "Undo";
            if (undoRequest > 0) undoRequest--;
            if (undoRequest <= 0) return;
        }
    }
    if (undoStack.empty()) {
        undoRequest = 0;
        return;
    }
    while (undoRequest > 0 && !undoStack.empty()) {
        EditSnap snap = std::move(undoStack.back());
        undoStack.pop_back();
        ApplyEdit(snap);
        undoRequest--;
    }
    undoRequest = 0;
    NoteUndoBaseline();
    previewStatus = "Undo";
}

static void TrimLine(std::string& s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
}

static void RaiseChannelCounts() {
    auto up = [](int& n, int need) {
        if (need < 0) need = 0;
        if (need > 5) need = 5;
        if (need > n) n = need;
    };
    for (const Clip& c : clips) {
        if (c.track >= kExtraAudio0 && c.track <= kExtraAudio0 + 4) up(gExtraAudio, c.track - kExtraAudio0 + 1);
        if (c.track >= kExtraGs0 && c.track <= kExtraGs0 + 4) up(gExtraGs, c.track - kExtraGs0 + 1);
    }
    for (OverlayFx& o : gOverlays) {
        if (o.lane < 0) o.lane = 0;
        if (o.lane > 5) o.lane = 5;
        up(gExtraFx, o.lane);
    }
}

bool LoadProject(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    char line[8192];
    if (!fgets(line, sizeof(line), f) || strncmp(line, "DWP1", 4) != 0) {
        fclose(f);
        return false;
    }
    ClearProject();
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "time ", 5) == 0) {
            currentTime = (float)atof(line + 5);
        } else if (strncmp(line, "snap ", 5) == 0) {
            snapEnabled = atoi(line + 5) != 0;
        } else if (strncmp(line, "repeat ", 7) == 0) {
            repeatOn = atoi(line + 7) != 0;
        } else if (strncmp(line, "pps ", 4) == 0) {
            float p = (float)atof(line + 4);
            if (p >= 1.0f && p <= 400.0f) pixelsPerSecond = p;
        } else if (strncmp(line, "master ", 7) == 0) {
            float g = (float)atof(line + 7);
            if (g < 0.0f) g = 0.0f;
            if (g > 1.5f) g = 1.5f;
            masterGain = g;
        } else if (strncmp(line, "aspect ", 7) == 0) {
            int a = atoi(line + 7);
            if (a >= 0 && a <= 4) exAspect = a;
        } else if (line[0] == 'M') {
            char type[32] = {0};
            float dur = 5.0f, aspect = 16.0f / 9.0f;
            if (sscanf(line, "M %31s %f %f", type, &dur, &aspect) == 3 && fgets(line, sizeof(line), f)) {
                std::string p = line;
                TrimLine(p);
                MediaItem m;
                m.path = p;
                m.type = type;
                m.duration = dur > 0.05f ? dur : 5.0f;
                m.aspect = aspect > 0.01f ? aspect : (16.0f / 9.0f);
                size_t slash = p.find_last_of("/\\");
                m.name = (slash == std::string::npos) ? p : p.substr(slash + 1);
                media.push_back(m);
            }
        } else if (strncmp(line, "CH ", 3) == 0) {
            int a = 0, g = 0, fxn = 0;
            if (sscanf(line, "CH %d %d %d", &a, &g, &fxn) == 3) {
                auto lim = [](int v) { if (v < 0) return 0; if (v > 5) return 5; return v; };
                gExtraAudio = lim(a);
                gExtraGs = lim(g);
                gExtraFx = lim(fxn);
            }
        } else if (line[0] == 'C' && line[1] == ' ') {
            Clip c;
            int fi = 0, fo = 0, nvol = 0, rev = 0;
            int got = sscanf(line, "C %d %f %f %f %f %d %d %d %d %d",
                       &c.mediaId, &c.startTime, &c.duration, &c.sourceOffset, &c.speed,
                       &fi, &fo, &c.track, &nvol, &rev);
            if (got == 9 || got == 10) {
                c.fadeIn = fi != 0;
                c.fadeOut = fo != 0;
                c.reverse = got == 10 && rev != 0;
                if (c.speed < 0.05f) c.speed = 1.0f;
                if (nvol < 0) nvol = 0;
                if (nvol > 64) nvol = 64;
                for (int i = 0; i < nvol; i++) {
                    if (!fgets(line, sizeof(line), f)) break;
                    VolPoint vp;
                    if (sscanf(line, "V %f %f", &vp.norm, &vp.gain) == 2) c.volume.push_back(vp);
                }
                clips.push_back(c);
            }
        } else if (line[0] == 'R' && line[1] == ' ' && !clips.empty()) {
            float a = 0, b = 0, vi = 0, vo = 0;
            if (sscanf(line, "R %f %f %f %f", &a, &b, &vi, &vo) == 4) {
                Clip& cl = clips.back();
                auto lim = [&](float v) {
                    if (v < 0) v = 0;
                    if (v > cl.duration) v = cl.duration;
                    return v;
                };
                cl.opIn = lim(a);
                cl.opOut = lim(b);
                cl.volIn = lim(vi);
                cl.volOut = lim(vo);
            }
        } else if (line[0] == 'F' && line[1] == ' ' && !clips.empty()) {
            Clip& c = clips.back();
            int eq = 0, rv = 0, dl = 0;
            float rt = 1.4f, tp = 120.0f;
            float e[8] = {};
            if (sscanf(line, "F %d %d %d %f %f %f %f %f %f %f %f %f %f",
                       &eq, &rv, &dl, &rt, &tp,
                       &e[0], &e[1], &e[2], &e[3], &e[4], &e[5], &e[6], &e[7]) == 13) {
                c.eqOn = eq != 0;
                c.reverbOn = rv != 0;
                c.delayOn = dl != 0;
                c.reverbTime = rt;
                c.delayTempo = tp;
                for (int i = 0; i < 8; i++) {
                    if (e[i] > 12.0f) e[i] = 12.0f;
                    if (e[i] < -12.0f) e[i] = -12.0f;
                    c.eqGain[i] = e[i];
                }
            }
        } else if (line[0] == 'E' && line[1] == ' ' && !clips.empty()) {
            char id[64] = {0};
            float dur = 1.0f;
            if (sscanf(line, "E %63s %f", id, &dur) >= 1) {
                Clip& c = clips.back();
                if (id[0] && strcmp(id, "-") != 0 && FxKnown(id)) c.fxOut = id;
                else c.fxOut.clear();
                if (dur >= 0.1f && dur <= 5.0f) c.fxDur = dur;
            }
        } else if (line[0] == 'B' && line[1] == ' ') {
            BusSegment b;
            if (sscanf(line, "B %f %f %f %f %f %f %f %f %f %f",
                       &b.start, &b.duration, &b.lightness, &b.contrast, &b.warmth, &b.tint,
                       &b.saturation, &b.shadow, &b.grain, &b.sharpen) == 10 && b.duration > 0.05f) {
                auto lim = [](float v) { return v < -1.0f ? -1.0f : (v > 1.0f ? 1.0f : v); };
                b.lightness = lim(b.lightness);
                b.contrast = lim(b.contrast);
                b.warmth = lim(b.warmth);
                b.tint = lim(b.tint);
                b.saturation = lim(b.saturation);
                b.shadow = lim(b.shadow);
                b.grain = Clamp01(b.grain);
                b.sharpen = Clamp01(b.sharpen);
                if (b.start < 0) b.start = 0;
                bus.push_back(b);
            }
        } else if (line[0] == 'O' && line[1] == ' ') {
            OverlayFx o;
            int dir = 1;
            int lane = 0;
            int n = sscanf(line, "O %d %f %f %f %f %f %f %f %f %d %d", &o.kind, &o.start, &o.duration, &o.x, &o.y, &o.scale, &o.rot, &o.opacity, &o.amount, &dir, &lane);
            if ((n == 9 || n == 10 || n == 11) && o.duration > 0.05f) {
                if (o.kind < 0 || o.kind >= OverlayKindCount()) o.kind = 0;
                if (o.start < 0) o.start = 0;
                o.scale = o.scale < 0.15f ? 0.15f : (o.scale > 4.0f ? 4.0f : o.scale);
                o.opacity = Clamp01(o.opacity);
                o.amount = Clamp01(o.amount);
                o.dir = (n >= 10 && dir < 0) ? -1 : 1;
                if (n == 11) {
                    if (lane < 0) lane = 0;
                    if (lane > 5) lane = 5;
                    o.lane = lane;
                }
                gOverlays.push_back(o);
            }
        } else if (line[0] == 'N' && line[1] == ' ' && !gOverlays.empty()) {
            float a = 0, b = 0, c = 0, d = 0;
            if (sscanf(line, "N %f %f %f %f", &a, &b, &c, &d) == 4) {
                auto u01 = [](float v) { return v < 0 ? 0 : (v > 1 ? 1 : v); };
                OverlayFx& o = gOverlays.back();
                o.knob[0] = u01(a);
                o.knob[1] = u01(b);
                o.knob[2] = u01(c);
                o.knob[3] = u01(d);
            }
        } else if (line[0] == 'H' && line[1] == ' ' && !gOverlays.empty()) {
            int ch = 0;
            float v = 0;
            if (sscanf(line, "H %d %f", &ch, &v) == 2 && ch >= 0 && ch < 7) {
                gOverlays.back().holdOn[ch] = true;
                gOverlays.back().hold[ch] = v;
            }
        } else if (line[0] == 'P' && line[1] == ' ' && !gOverlays.empty()) {
            int ch = 0;
            float t = 0, v = 0;
            if (sscanf(line, "P %d %f %f", &ch, &t, &v) == 3 && ch >= 0 && ch < 7 && t >= 0) {
                OverlayRecord(gOverlays.back().anim[ch], t, v);
            }
        } else if (line[0] == 'Q' && line[1] == ' ' && !clips.empty()) {
            OverlayFx o;
            int dir = 1;
            int n = sscanf(line, "Q %d %f %f %f %f %f %f %d %f %f %f %f",
                           &o.kind, &o.x, &o.y, &o.scale, &o.rot, &o.opacity, &o.amount, &dir,
                           &o.knob[0], &o.knob[1], &o.knob[2], &o.knob[3]);
            if (n >= 8) {
                if (o.kind < 0 || o.kind >= OverlayKindCount()) o.kind = 0;
                if (o.scale < 0.15f) o.scale = 0.15f;
                if (o.scale > 4.0f) o.scale = 4.0f;
                o.opacity = Clamp01(o.opacity);
                o.amount = Clamp01(o.amount);
                o.dir = dir < 0 ? -1 : 1;
                for (int k = 0; k < 4; k++) o.knob[k] = Clamp01(o.knob[k]);
                if ((int)clips.back().picFx.size() < 8) clips.back().picFx.push_back(o);
            }
        } else if (line[0] == 'W' && line[1] == ' ' && !clips.empty()) {
            ClipMask m;
            int n = sscanf(line, "W %d %f %f %f %f %f %f %f %f", &m.kind, &m.x, &m.y, &m.size, &m.aspect, &m.feather, &m.blur, &m.border, &m.borderOp);
            if (n >= 5) {
                if (m.kind < 0 || m.kind >= MaskShapeCount()) m.kind = 0;
                if (m.size < 0.04f) m.size = 0.04f;
                if (m.size > 1.6f) m.size = 1.6f;
                if (m.aspect < 0.15f) m.aspect = 0.15f;
                if (m.aspect > 4.0f) m.aspect = 4.0f;
                if (m.feather < 0.0f) m.feather = 0.0f;
                if (m.feather > 0.45f) m.feather = 0.45f;
                if (m.blur < 0.0f) m.blur = 0.0f;
                if (m.blur > 1.0f) m.blur = 1.0f;
                if (m.border < 0.0f) m.border = 0.0f;
                if (m.border > 1.0f) m.border = 1.0f;
                if (m.borderOp < 0.0f) m.borderOp = 0.0f;
                if (m.borderOp > 1.0f) m.borderOp = 1.0f;
                if ((int)clips.back().masks.size() < 4) clips.back().masks.push_back(m);
            }
        } else if (line[0] == 'G' && line[1] == ' ' && !clips.empty()) {
            float a, b, c, d, e, f0, g0, h;
            if (sscanf(line, "G %f %f %f %f %f %f %f %f", &a, &b, &c, &d, &e, &f0, &g0, &h) == 8) {
                Clip& cl = clips.back();
                cl.gradeLight = Lim11(a);
                cl.gradeContrast = Lim11(b);
                cl.gradeWarm = Lim11(c);
                cl.gradeTint = Lim11(d);
                cl.gradeSat = Lim11(e);
                cl.gradeShadow = Lim11(f0);
                cl.gradeGrain = Clamp01(g0);
                cl.gradeSharp = Clamp01(h);
            }
        } else if (strncmp(line, "SR ", 3) == 0 && !clips.empty()) {
            int on = 0;
            float rin = 1.0f, rp = 4.0f, rout = 1.0f, rat = 0.5f;
            if (sscanf(line, "SR %d %f %f %f %f", &on, &rin, &rp, &rout, &rat) == 5) {
                Clip& cl = clips.back();
                cl.ramp = on != 0;
                cl.rampIn = ClampPlaySpeed(rin);
                cl.rampPeak = ClampPlaySpeed(rp);
                cl.rampOut = ClampPlaySpeed(rout);
                cl.rampAt = rat;
                if (cl.rampAt < 0.08f) cl.rampAt = 0.08f;
                if (cl.rampAt > 0.92f) cl.rampAt = 0.92f;
            }
        } else if (line[0] == 'A' && line[1] == ' ' && !clips.empty()) {
            int kind = -1, dir = 0, out = 1, modern = 0, fadeIn = 1;
            float speed = 1.0f, zoom = 1.0f, spin = 0.0f, opacity = 1.0f, zoom0 = 0.0f;
            int n = sscanf(line, "A %d %d %f %d %f %f %d %f %f %d", &kind, &dir, &speed, &out, &zoom, &spin, &modern, &opacity, &zoom0, &fadeIn);
            if (n >= 1) {
                Clip& cl = clips.back();
                if (kind < 0 || kind >= kAnimCount) cl.anim = -1;
                else {
                    cl.anim = kind;
                    if (dir < 0) dir = 0;
                    if (dir > 3) dir = 3;
                    cl.animDir = dir;
                    if (kind == 15) {
                        if (speed < 0.5f) speed = 0.5f;
                        if (speed > 8.0f) speed = 8.0f;
                    } else {
                        if (speed < 0.25f) speed = 0.25f;
                        if (speed > 3.0f) speed = 3.0f;
                    }
                    cl.animSpeed = speed;
                    cl.animOut = out ? 1 : 0;
                    if (kind == 18) {
                        if (zoom < 0.0f) zoom = 0.0f;
                        if (zoom > 3.0f) zoom = 3.0f;
                    } else {
                        if (zoom < 0.2f) zoom = 0.2f;
                        if (zoom > 2.5f) zoom = 2.5f;
                    }
                    if (spin < -360.0f) spin = -360.0f;
                    if (spin > 360.0f) spin = 360.0f;
                    if (n < 7) MigrateAnimSliders(kind, zoom, spin);
                    cl.animZoom = zoom;
                    cl.animSpin = spin;
                    if (n < 8) opacity = 1.0f;
                    if (opacity < 0.0f) opacity = 0.0f;
                    if (opacity > 1.0f) opacity = 1.0f;
                    cl.animOpacity = opacity;
                    if (n < 9) zoom0 = 0.0f;
                    if (zoom0 < 0.0f) zoom0 = 0.0f;
                    if (zoom0 > 3.0f) zoom0 = 3.0f;
                    cl.animZoom0 = zoom0;
                    if (n < 10) fadeIn = 1;
                    cl.animIn = fadeIn ? 1 : 0;
                }
            }
        } else if (line[0] == 'K' && line[1] == ' ' && !clips.empty()) {
            float a = 0.35f, b = 0.22f, ck = 0.8f, x = 0, y = 0, sc = 1, op = 1, aspect = 1, rot = 0, shade = 0, thick = 22;
            int mute = 0, fit = 0;
            int n = sscanf(line, "K %f %f %f %f %f %f %d %f %f %f %d %f %f", &a, &b, &ck, &x, &y, &sc, &mute, &op, &aspect, &rot, &fit, &shade, &thick);
            if (n >= 3) {
                clips.back().keySim = LimRange(a, -0.5f, 1.0f);
                clips.back().keySoft = Clamp01(b);
                clips.back().keySpill = Clamp01(ck);
            }
            if (n >= 6) {
                clips.back().gsX = x < -2.0f ? -2.0f : (x > 2.0f ? 2.0f : x);
                clips.back().gsY = y < -2.0f ? -2.0f : (y > 2.0f ? 2.0f : y);
                clips.back().gsScale = sc < 0.05f ? 0.05f : (sc > 4.0f ? 4.0f : sc);
            }
            if (n >= 7) clips.back().muted = mute != 0;
            if (n >= 8) clips.back().gsOpacity = Clamp01(op);
            if (n >= 9) clips.back().gsAspect = aspect < 0.2f ? 0.2f : (aspect > 4.0f ? 4.0f : aspect);
            if (n >= 10) clips.back().gsRot = rot < -360.0f ? -360.0f : (rot > 360.0f ? 360.0f : rot);
            if (n >= 11) clips.back().gsFit = (fit == 1 || fit == 2) ? fit : 0;
            if (n >= 12) clips.back().gsShade = Clamp01(shade);
            if (n >= 13) {
                if (thick < 0.0f) thick = 0.0f;
                if (thick > 80.0f) thick = 80.0f;
                clips.back().gsShadeSize = thick;
            }
        } else if (line[0] == 'Y' && line[1] == ' ') {
            float tr, tg, tb, bp, br, bg, bb, gr, gg, gb;
            int border = 1, back = 0;
            if (sscanf(line, "Y %f %f %f %d %f %f %f %f %f %f %f %d",
                       &tr, &tg, &tb, &border, &bp, &br, &bg, &bb, &gr, &gg, &gb, &back) == 12) {
                subStyle.text[0] = Clamp01(tr); subStyle.text[1] = Clamp01(tg); subStyle.text[2] = Clamp01(tb);
                subStyle.border = border != 0;
                subStyle.borderPx = bp < 0 ? 0 : (bp > 8 ? 8 : bp);
                subStyle.edge[0] = Clamp01(br); subStyle.edge[1] = Clamp01(bg); subStyle.edge[2] = Clamp01(bb);
                subStyle.bg[0] = Clamp01(gr); subStyle.bg[1] = Clamp01(gg); subStyle.bg[2] = Clamp01(gb);
                subStyle.background = back != 0;
            }
        } else if (line[0] == 'Z' && line[1] == ' ') {
            float z = 0.55f, sc = 1.0f;
            int n = sscanf(line + 2, "%f %f", &z, &sc);
            if (n >= 1) subStyle.bgAlpha = Clamp01(z);
            if (n >= 2) subStyle.fontScale = sc < 0.3f ? 0.3f : (sc > 3.0f ? 3.0f : sc);
        } else if (line[0] == 'U' && line[1] == ' ') {
            float st = 0, dur = 3;
            char* rest = line + 2;
            if (sscanf(rest, "%f %f", &st, &dur) == 2) {
                while (*rest && *rest != ' ') rest++;
                if (*rest) rest++;
                while (*rest && *rest != ' ') rest++;
                if (*rest) rest++;
                Subtitle s;
                s.start = st < 0 ? 0 : st;
                s.duration = dur < 0.2f ? 0.2f : dur;
                s.text = rest;
                TrimLine(s.text);
                subs.push_back(s);
            }
        } else if (line[0] == 'T' && line[1] == ' ') {
            int kind = 0, face = 0, scriptLine = 0;
            float st = 0, dur = 4, x = 0.5f, y = 0.5f;
            float fr = 1, fg = 1, fb = 1, er = 0, eg = 0, eb = 0, edgeAmt = 0, shade = 0.5f;
            char* rest = line + 2;
            int n = sscanf(rest, "%d %f %f %f %f %f %f %f %f %f %f %f %f %d %d",
                &kind, &st, &dur, &x, &y, &fr, &fg, &fb, &er, &eg, &eb, &edgeAmt, &shade, &face, &scriptLine);
            if (n >= 5) {
                int skip = (n == 15) ? 15 : 5;
                for (int k = 0; k < skip; k++) {
                    while (*rest && *rest != ' ') rest++;
                    if (*rest) rest++;
                }
                std::string body = rest;
                TrimLine(body);
                TitleCard card;
                card.kind = kind < 0 ? 0 : (kind >= kTitleKinds ? kTitleKinds - 1 : kind);
                card.start = st < 0 ? 0 : st;
                card.duration = dur < 0.2f ? 0.2f : dur;
                card.x = x < 0.02f ? 0.02f : (x > 0.98f ? 0.98f : x);
                card.y = y < 0.02f ? 0.02f : (y > 0.98f ? 0.98f : y);
                TitleLook(card);
                if (n == 15) {
                    card.fill[0] = Clamp01(fr); card.fill[1] = Clamp01(fg); card.fill[2] = Clamp01(fb);
                    card.edge[0] = Clamp01(er); card.edge[1] = Clamp01(eg); card.edge[2] = Clamp01(eb);
                    if (edgeAmt < 0.0f) edgeAmt = 0.0f;
                    if (edgeAmt > 0.08f) edgeAmt = 0.08f;
                    card.edgeAmt = edgeAmt;
                    card.shade = Clamp01(shade);
                    card.face = (face < 0 || face >= kFaceCount) ? 0 : face;
                    card.scriptLine = scriptLine ? 1 : 0;
                }
                size_t tab = body.find('\t');
                if (tab == std::string::npos) card.text = body;
                else {
                    card.text = body.substr(0, tab);
                    std::string tail = body.substr(tab + 1);
                    size_t tab2 = tail.find('\t');
                    if (tab2 == std::string::npos) {
                        card.sub = tail;
                    } else {
                        card.sub = tail.substr(0, tab2);
                        float sc = 1.0f;
                        const char* scaleTxt = tail.c_str() + tab2 + 1;
                        if (sscanf(scaleTxt, "%f", &sc) == 1) {
                            if (sc < 0.25f) sc = 0.25f;
                            if (sc > 3.0f) sc = 3.0f;
                            card.typeScale = sc;
                        }
                        const char* tab3 = strchr(scaleTxt, '\t');
                        if (tab3 && tab3[1]) {
                            const char* motion = tab3 + 1;
                            const char* rotTxt = nullptr;
                            if (motion[0] == 'R' || motion[0] == 'r') {
                                rotTxt = motion;
                            } else {
                                int ak = -1, ad = 0, ao = 1, modern = 0, ain = 1;
                                float aspd = 1.0f, az = 1.0f, ar = 0.0f, aop = 1.0f, az0 = 0.0f;
                                int got = sscanf(motion, "%d %d %f %d %f %f %d %f %f %d", &ak, &ad, &aspd, &ao, &az, &ar, &modern, &aop, &az0, &ain);
                                if (got >= 1 && ak >= 0 && ak < kAnimCount) {
                                    card.anim = ak;
                                    if (ad < 0) ad = 0;
                                    if (ad > 3) ad = 3;
                                    card.animDir = ad;
                                    if (ak == 15) {
                                        if (aspd < 0.5f) aspd = 0.5f;
                                        if (aspd > 8.0f) aspd = 8.0f;
                                    } else {
                                        if (aspd < 0.25f) aspd = 0.25f;
                                        if (aspd > 3.0f) aspd = 3.0f;
                                    }
                                    card.animSpeed = aspd;
                                    card.animOut = ao ? 1 : 0;
                                    if (ak == 18) {
                                        if (az < 0.0f) az = 0.0f;
                                        if (az > 3.0f) az = 3.0f;
                                    } else {
                                        if (az < 0.2f) az = 0.2f;
                                        if (az > 2.5f) az = 2.5f;
                                    }
                                    if (ar < -360.0f) ar = -360.0f;
                                    if (ar > 360.0f) ar = 360.0f;
                                    if (got < 7) MigrateAnimSliders(ak, az, ar);
                                    card.animZoom = az;
                                    card.animSpin = ar;
                                    if (got < 8) aop = 1.0f;
                                    if (aop < 0.0f) aop = 0.0f;
                                    if (aop > 1.0f) aop = 1.0f;
                                    card.animOpacity = aop;
                                    if (got < 9) az0 = 0.0f;
                                    if (az0 < 0.0f) az0 = 0.0f;
                                    if (az0 > 3.0f) az0 = 3.0f;
                                    card.animZoom0 = az0;
                                    if (got < 10) ain = 1;
                                    card.animIn = ain ? 1 : 0;
                                }
                                const char* tab4 = strchr(motion, '\t');
                                if (tab4 && tab4[1]) rotTxt = tab4 + 1;
                            }
                            if (rotTxt && (rotTxt[0] == 'R' || rotTxt[0] == 'r')) {
                                float rv = 0.0f;
                                if (sscanf(rotTxt + 1, "%f", &rv) == 1) {
                                    if (rv < -180.0f) rv = -180.0f;
                                    if (rv > 180.0f) rv = 180.0f;
                                    card.rot = rv;
                                }
                            }
                        }
                        const char* thickTxt = strstr(scaleTxt, "\tS");
                        if (thickTxt && thickTxt[2]) {
                            float tv = 1.0f;
                            if (sscanf(thickTxt + 2, "%f", &tv) == 1) {
                                if (tv < 0.0f) tv = 0.0f;
                                if (tv > 3.0f) tv = 3.0f;
                                card.shadeThick = tv;
                            }
                        }
                    }
                    TrimLine(card.sub);
                }
                titles.push_back(card);
            }
        }
    }
    fclose(f);
    for (auto& m : media) {
#ifdef HAVE_FFMPEG
        float saved = m.duration;
        if (m.type != "image") {
            float probed = ProbeDuration(m.path);
            if (probed > 0.05f) m.duration = std::max(saved, probed);
        }
        MakeThumbnail(m);
#else
        (void)m;
#endif
    }
    RaiseChannelCounts();
    BakeLoadedGsImages();
    shownLocal = -1000.0f;
    return true;
}

static std::mutex gWaveMu;
static std::map<std::string, int> gWaveState;
static std::map<std::string, std::vector<unsigned char>> gWavePeaks;

#ifdef HAVE_FFMPEG
static std::vector<unsigned char> DecodeWavePeaks(const std::string& path, float durationHint) {
    std::vector<unsigned char> peaks;
    AVFormatContext* fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) < 0) return peaks;
    if (avformat_find_stream_info(fmt, nullptr) < 0) { avformat_close_input(&fmt); return peaks; }
    int as = -1;
    for (unsigned i = 0; i < fmt->nb_streams; i++) {
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) { as = (int)i; break; }
    }
    if (as < 0) { avformat_close_input(&fmt); return peaks; }
    const AVCodec* codec = avcodec_find_decoder(fmt->streams[as]->codecpar->codec_id);
    AVCodecContext* ctx = codec ? avcodec_alloc_context3(codec) : nullptr;
    if (!ctx || avcodec_parameters_to_context(ctx, fmt->streams[as]->codecpar) < 0
        || avcodec_open2(ctx, codec, nullptr) < 0 || ctx->sample_rate <= 0) {
        if (ctx) avcodec_free_context(&ctx);
        avformat_close_input(&fmt);
        return peaks;
    }
    float dur = durationHint;
    if (fmt->duration > 0) dur = (float)fmt->duration / (float)AV_TIME_BASE;
    if (dur < 0.05f) dur = durationHint > 0.05f ? durationHint : 1.0f;
    int buckets = (int)(dur * 2.0f);
    if (buckets < 32) buckets = 32;
    if (buckets > 2000) buckets = 2000;
    std::vector<float> acc((size_t)buckets, 0.0f);
    AVChannelLayout outLayout;
    av_channel_layout_default(&outLayout, 1);
    AVChannelLayout fallback;
    const AVChannelLayout* inLay = &ctx->ch_layout;
    bool usedFallback = false;
    if (ctx->ch_layout.nb_channels <= 0) {
        av_channel_layout_default(&fallback, 2);
        inLay = &fallback;
        usedFallback = true;
    }
    SwrContext* swr = nullptr;
    const int rate = 8000;
    bool swrOk = swr_alloc_set_opts2(&swr, &outLayout, AV_SAMPLE_FMT_S16, rate,
                                     inLay, ctx->sample_fmt, ctx->sample_rate, 0, nullptr) >= 0
        && swr && swr_init(swr) >= 0;
    av_channel_layout_uninit(&outLayout);
    if (usedFallback) av_channel_layout_uninit(&fallback);
    if (!swrOk) {
        if (swr) swr_free(&swr);
        avcodec_free_context(&ctx);
        avformat_close_input(&fmt);
        return peaks;
    }
    AVPacket* pkt = av_packet_alloc();
    AVFrame* fr = av_frame_alloc();
    if (!pkt || !fr) {
        if (pkt) av_packet_free(&pkt);
        if (fr) av_frame_free(&fr);
        swr_free(&swr);
        avcodec_free_context(&ctx);
        avformat_close_input(&fmt);
        return peaks;
    }
    int audioPackets = 0;
    while (audioPackets < 8000 && av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index != as) { av_packet_unref(pkt); continue; }
        audioPackets++;
        if (avcodec_send_packet(ctx, pkt) == 0) {
            while (avcodec_receive_frame(ctx, fr) == 0) {
                int outCount = (int)av_rescale_rnd(swr_get_delay(swr, ctx->sample_rate) + fr->nb_samples,
                                                    rate, ctx->sample_rate, AV_ROUND_UP);
                if (outCount < 1) outCount = 1;
                std::vector<int16_t> tmp((size_t)outCount + 8);
                uint8_t* planes[1] = { (uint8_t*)tmp.data() };
                int got = swr_convert(swr, planes, outCount, (const uint8_t**)fr->data, fr->nb_samples);
                if (got <= 0) continue;
                double pts = 0;
                if (fr->best_effort_timestamp != AV_NOPTS_VALUE)
                    pts = fr->best_effort_timestamp * av_q2d(fmt->streams[as]->time_base);
                else if (fr->pts != AV_NOPTS_VALUE)
                    pts = fr->pts * av_q2d(fmt->streams[as]->time_base);
                if (pts < 0) pts = 0;
                for (int s = 0; s < got; s++) {
                    double sampleT = pts + (double)s / (double)rate;
                    int bucket = (int)(sampleT / (double)dur * (double)buckets);
                    if (bucket < 0) bucket = 0;
                    if (bucket >= buckets) bucket = buckets - 1;
                    float amp = std::fabs((float)tmp[(size_t)s]) / 32768.0f;
                    if (amp > acc[(size_t)bucket]) acc[(size_t)bucket] = amp;
                }
            }
        }
        av_packet_unref(pkt);
    }
    av_packet_free(&pkt);
    av_frame_free(&fr);
    swr_free(&swr);
    avcodec_free_context(&ctx);
    avformat_close_input(&fmt);
    float peak = 0;
    for (float v : acc) if (v > peak) peak = v;
    peaks.assign((size_t)buckets, 0);
    if (peak > 0.0008f) {
        for (int i = 0; i < buckets; i++) {
            float n = acc[(size_t)i] / peak;
            if (n > 1) n = 1;
            peaks[(size_t)i] = (unsigned char)(n * 255.0f + 0.5f);
        }
    }
    return peaks;
}
#endif

static void RequestWave(int mediaId) {
#ifdef HAVE_FFMPEG
    if (mediaId < 0 || mediaId >= (int)media.size()) return;
    if (media[mediaId].type == "image") return;
    if (media[mediaId].path.rfind("solid:", 0) == 0) return;
    std::string path = media[mediaId].path;
    float dur = media[mediaId].duration;
    {
        std::lock_guard<std::mutex> lock(gWaveMu);
        int& st = gWaveState[path];
        if (st != 0) return;
        st = 1;
    }
    std::thread([path, dur]() {
        std::vector<unsigned char> peaks = DecodeWavePeaks(path, dur);
        std::lock_guard<std::mutex> lock(gWaveMu);
        gWavePeaks[path] = std::move(peaks);
        gWaveState[path] = 2;
    }).detach();
#else
    (void)mediaId;
#endif
}

static bool CopyWave(const std::string& path, std::vector<unsigned char>& out) {
    std::lock_guard<std::mutex> lock(gWaveMu);
    auto it = gWaveState.find(path);
    if (it == gWaveState.end() || it->second != 2) return false;
    out = gWavePeaks[path];
    return true;
}

static void DrawFadeGraph(ImDrawList* dl, ImVec2 a, ImVec2 b, float dur, float inSec, float outSec, ImU32 col) {
    if (!dl || dur < 0.05f) return;
    if (inSec <= 0.02f && outSec <= 0.02f) return;
    float w = b.x - a.x;
    float h = b.y - a.y;
    if (w < 6.0f || h < 6.0f) return;
    const int steps = 24;
    ImVec2 prev(0, 0);
    for (int i = 0; i <= steps; i++) {
        float u = (float)i / (float)steps;
        float o = RampAt(dur * u, dur, inSec, outSec);
        ImVec2 p(a.x + w * u, b.y - 1.0f - o * (h - 2.0f));
        if (i) dl->AddLine(prev, p, col, 1.6f);
        prev = p;
    }
    auto mark = [&](float local) {
        float x = a.x + w * (local / dur);
        float o = RampAt(local, dur, inSec, outSec);
        dl->AddCircleFilled(ImVec2(x, b.y - 1.0f - o * (h - 2.0f)), 3.4f, col);
    };
    if (inSec > 0.02f) mark(std::min(dur, inSec));
    if (outSec > 0.02f) mark(std::max(0.0f, dur - outSec));
}

static float VolPointY(float top, float bot, float g) {
    float h = bot - top;
    if (g < 0) g = 0;
    if (g > 1) g = 1;
    return bot - 1.0f - g * (h - 2.0f);
}

static bool VolPointHidden(const Clip& c, float norm) {
    float dur = c.duration;
    if (dur <= 0.05f) return false;
    float local = norm * dur;
    if (c.volIn > 0.02f && local < c.volIn - 0.02f) return true;
    if (c.volOut > 0.02f && dur - local < c.volOut - 0.02f) return true;
    return false;
}

static int FindVolPoint(const Clip& c, float norm, float tol) {
    int best = -1;
    float bd = tol;
    for (int i = 0; i < (int)c.volume.size(); i++) {
        float d = std::fabs(c.volume[i].norm - norm);
        if (d <= bd) { bd = d; best = i; }
    }
    return best;
}

static int EnsureFadeAnchor(Clip& c, int side) {
    EnsureEnvelope(c);
    float dur = c.duration;
    if (dur <= 0.05f) return -1;
    float len = side < 0 ? c.volIn : c.volOut;
    if (len <= 0.02f) return -1;
    float n = side < 0 ? len / dur : 1.0f - len / dur;
    if (n < 0.012f) n = 0.012f;
    if (n > 0.988f) n = 0.988f;
    int idx = FindVolPoint(c, n, 0.035f);
    if (idx == 0 || idx == (int)c.volume.size() - 1) idx = -1;
    if (idx >= 0) return idx;
    float g = EnvAtNorm(c, n);
    size_t at = 1;
    while (at < c.volume.size() && c.volume[at].norm < n) at++;
    if (at >= c.volume.size()) at = c.volume.size() - 1;
    c.volume.insert(c.volume.begin() + (std::ptrdiff_t)at, {n, g});
    return (int)at;
}

static void MoveFadeAnchor(Clip& c, int side, float oldLen) {
    EnsureEnvelope(c);
    float dur = c.duration;
    if (dur <= 0.05f) return;
    float len = side < 0 ? c.volIn : c.volOut;
    float oldN = side < 0 ? oldLen / dur : 1.0f - oldLen / dur;
    if (len <= 0.02f) {
        int idx = FindVolPoint(c, oldN, 0.045f);
        if (idx > 0 && idx < (int)c.volume.size() - 1) c.volume.erase(c.volume.begin() + idx);
        return;
    }
    float n = side < 0 ? len / dur : 1.0f - len / dur;
    if (n < 0.012f) n = 0.012f;
    if (n > 0.988f) n = 0.988f;
    int idx = FindVolPoint(c, oldN, 0.045f);
    if (idx <= 0 || idx >= (int)c.volume.size() - 1) idx = FindVolPoint(c, n, 0.045f);
    if (idx <= 0 || idx >= (int)c.volume.size() - 1) {
        EnsureFadeAnchor(c, side);
        return;
    }
    float lo = c.volume[idx - 1].norm + 0.01f;
    float hi = c.volume[idx + 1].norm - 0.01f;
    if (n < lo) n = lo;
    if (n > hi) n = hi;
    c.volume[idx].norm = n;
    if (side < 0) c.volIn = n * dur;
    else c.volOut = (1.0f - n) * dur;
}

static int FadeHandleRole(const Clip& c, ImVec2 wp0, ImVec2 wp1, float w, ImVec2 mouse) {
    float dur = c.duration;
    if (dur <= 0.05f) return 0;
    auto hit = [&](float local) {
        if (local <= 0.02f || local >= dur - 0.02f) return false;
        float u = local / dur;
        float g = EnvAtNorm(c, u);
        float px = wp0.x + u * w;
        float py = VolPointY(wp0.y, wp1.y, g);
        float dx = mouse.x - px;
        float dy = mouse.y - py;
        return dx * dx + dy * dy <= 196.0f;
    };
    if (c.volIn > 0.02f && hit(c.volIn)) return 1;
    if (c.volOut > 0.02f && hit(dur - c.volOut)) return 2;
    return 0;
}

static void DrawVolumeLine(ImDrawList* dl, ImVec2 a, ImVec2 b, const Clip& c) {
    if (!dl) return;
    float dur = c.duration;
    if (dur < 0.05f) return;
    float w = b.x - a.x;
    float h = b.y - a.y;
    if (w < 6.0f || h < 6.0f) return;
    const int steps = 48;
    ImVec2 prev(0, 0);
    ImU32 col = IM_COL32(255, 210, 70, 240);
    for (int i = 0; i <= steps; i++) {
        float u = (float)i / (float)steps;
        float local = dur * u;
        float g = EnvAtNorm(c, u) * VolumeEdge(local, dur, c.volIn, c.volOut);
        if (g < 0) g = 0;
        if (g > 1) g = 1;
        ImVec2 p(a.x + w * u, VolPointY(a.y, b.y, g));
        if (i) dl->AddLine(prev, p, col, 1.8f);
        prev = p;
    }
    auto mark = [&](float local) {
        if (local < 0) local = 0;
        if (local > dur) local = dur;
        float u = local / dur;
        float g = EnvAtNorm(c, u);
        dl->AddCircleFilled(ImVec2(a.x + w * u, VolPointY(a.y, b.y, g)), 5.2f, IM_COL32(255, 255, 255, 255));
    };
    if (c.volIn > 0.02f) mark(std::min(dur, c.volIn));
    if (c.volOut > 0.02f) mark(std::max(0.0f, dur - c.volOut));
}

static bool AudioArrowHit(ImVec2 a, ImVec2 b, ImVec2 m) {
    float cx = (a.x + b.x) * 0.5f;
    float cy = (a.y + b.y) * 0.5f;
    float dx = m.x - cx;
    float dy = m.y - cy;
    return dx * dx + dy * dy <= 121.0f;
}

static void DrawAudioArrow(ImDrawList* dl, ImVec2 a, ImVec2 b, bool open) {
    if (!dl) return;
    if (b.x - a.x < 18.0f) return;
    float cx = (a.x + b.x) * 0.5f;
    float cy = (a.y + b.y) * 0.5f;
    dl->AddCircleFilled(ImVec2(cx, cy), 8.0f, IM_COL32(0, 0, 0, 150));
    ImU32 col = IM_COL32(255, 214, 70, 245);
    if (open)
        dl->AddTriangleFilled(ImVec2(cx - 5.5f, cy + 3.0f), ImVec2(cx + 5.5f, cy + 3.0f), ImVec2(cx, cy - 4.5f), col);
    else
        dl->AddTriangleFilled(ImVec2(cx - 5.5f, cy - 3.0f), ImVec2(cx + 5.5f, cy - 3.0f), ImVec2(cx, cy + 4.5f), col);
}

static bool LaneHasAudioOpen(int track) {
    for (int i = 0; i < (int)clips.size(); i++)
        if (clips[i].track == track && clips[i].audioOpen) return true;
    return false;
}

static void DrawClipBody(ImDrawList* dl, ImVec2 cp0, ImVec2 cp1, const Clip& c) {
    if (!dl || c.mediaId < 0 || c.mediaId >= (int)media.size()) return;
    const MediaItem& m = media[c.mediaId];
    if (m.type != "image" && m.path.rfind("solid:", 0) != 0) {
        RequestWave(c.mediaId);
        std::vector<unsigned char> peaks;
        if (CopyWave(m.path, peaks) && !peaks.empty()) {
            float w = cp1.x - cp0.x;
            float h = cp1.y - cp0.y;
            if (w >= 8.0f && h >= 8.0f) {
                float dur = m.duration > 0.05f ? m.duration : 1.0f;
                int n = (int)peaks.size();
                float midY = (cp0.y + cp1.y) * 0.5f;
                float maxH = h * 0.42f;
                int bars = (int)(w / 3.0f);
                if (bars < 1) bars = 1;
                if (bars > 2000) bars = 2000;
                ImU32 col = IM_COL32(255, 255, 255, 210);
                for (int i = 0; i < bars; i++) {
                    float u0 = ClipMediaAt(c, c.duration * ((float)i / (float)bars));
                    float u1 = ClipMediaAt(c, c.duration * ((float)(i + 1) / (float)bars));
                    int i0 = (int)(u0 / dur * (float)n);
                    int i1 = (int)(u1 / dur * (float)n);
                    if (i0 > i1) std::swap(i0, i1);
                    if (i0 < 0) i0 = 0;
                    if (i1 < 0) i1 = 0;
                    if (i0 >= n) i0 = n - 1;
                    if (i1 >= n) i1 = n - 1;
                    unsigned char pk = 0;
                    for (int k = i0; k <= i1; k++) if (peaks[(size_t)k] > pk) pk = peaks[(size_t)k];
                    float bh = maxH * ((float)pk / 255.0f);
                    if (bh < 0.6f) continue;
                    float x = cp0.x + (float)i * 3.0f + 1.0f;
                    dl->AddLine(ImVec2(x, midY - bh), ImVec2(x, midY + bh), col, 1.35f);
                }
            }
        }
    }
}

static bool FontFileSafe(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    unsigned char hdr[12];
    if (fread(hdr, 1, 12, f) != 12) { fclose(f); return false; }
    bool ttf = (hdr[0] == 0x00 && hdr[1] == 0x01 && hdr[2] == 0x00 && hdr[3] == 0x00)
        || (hdr[0] == 't' && hdr[1] == 'r' && hdr[2] == 'u' && hdr[3] == 'e');
    if (!ttf) { fclose(f); return false; }
    int ntab = ((int)hdr[4] << 8) | (int)hdr[5];
    if (ntab < 1 || ntab > 64) { fclose(f); return false; }
    bool glyf = false;
    bool bad = false;
    for (int i = 0; i < ntab; i++) {
        unsigned char rec[16];
        if (fread(rec, 1, 16, f) != 16) { bad = true; break; }
        if (rec[0] == 'f' && rec[1] == 'v' && rec[2] == 'a' && rec[3] == 'r') bad = true;
        if (rec[0] == 'C' && rec[1] == 'F' && rec[2] == 'F') bad = true;
        if (rec[0] == 'g' && rec[1] == 'l' && rec[2] == 'y' && rec[3] == 'f') glyf = true;
    }
    fclose(f);
    return glyf && !bad;
}

#ifdef _MSC_VER
#pragma optimize("", off)
#endif
int main(int argc, char* argv[]) {
#ifdef _WIN32
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER) < 0) return 1;

#ifdef HAVE_FFMPEG
    {
        SDL_AudioSpec want;
        SDL_zero(want);
        want.freq = 48000;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 1024;
        audioDev = SDL_OpenAudioDevice(nullptr, 0, &want, nullptr, 0);
        if (audioDev) SDL_PauseAudioDevice(audioDev, 1);
    }
#endif

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 1);
    SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 4);

    SDL_Window* window = SDL_CreateWindow("DaniWorldsStudio FFmpeg 56",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1600, 900,
        SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    SDL_GLContext gl_context = window ? SDL_GL_CreateContext(window) : nullptr;
    if (!window || !gl_context) {
        if (gl_context) SDL_GL_DeleteContext(gl_context);
        if (window) SDL_DestroyWindow(window);
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLEBUFFERS, 0);
        SDL_GL_SetAttribute(SDL_GL_MULTISAMPLESAMPLES, 0);
        window = SDL_CreateWindow("DaniWorldsStudio FFmpeg 56",
            SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1600, 900,
            SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
        if (!window) { SDL_Quit(); return 1; }
        gl_context = SDL_GL_CreateContext(window);
        if (!gl_context) { SDL_Quit(); return 1; }
    }
    SDL_GL_MakeCurrent(window, gl_context);
    SDL_GL_SetSwapInterval(1);
    glEnable(GL_MULTISAMPLE);
    pglUseProgram = (PFN_glUseProgramProc)SDL_GL_GetProcAddress("glUseProgram");
    HWND hwnd = GetSDLWindowHandle(window);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigWindowsMoveFromTitleBarOnly = true;
    io.Fonts->TexDesiredWidth = 8192;
    io.Fonts->Flags |= ImFontAtlasFlags_NoPowerOfTwoHeight;
    ImGui::StyleColorsDark();
    {
        static const ImWchar ranges[] = { 0x0020, 0x00FF, 0x0590, 0x05FF, 0 };
        static const ImWchar latinRanges[] = { 0x0020, 0x00FF, 0 };
        ImFontConfig uiCfg;
        uiCfg.OversampleH = 2;
        uiCfg.OversampleV = 2;
        uiCfg.PixelSnapH = false;
        if (!io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 22.0f, &uiCfg, ranges))
            io.Fonts->AddFontDefault();
        ImFontConfig subCfg;
        subCfg.OversampleH = 3;
        subCfg.OversampleV = 3;
        subCfg.PixelSnapH = false;
        subtitleFont = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", 160.0f, &subCfg, ranges);
        if (!subtitleFont)
            subtitleFont = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\arial.ttf", 160.0f, &subCfg, ranges);
        ImFontConfig lookCfg;
        lookCfg.OversampleH = 2;
        lookCfg.OversampleV = 2;
        lookCfg.PixelSnapH = false;
        auto addFace = [&](const char* const* paths, int count, const ImWchar* glyphs) -> ImFont* {
            for (int i = 0; i < count; i++) {
                if (!FontFileSafe(paths[i])) continue;
                ImFont* got = io.Fonts->AddFontFromFileTTF(paths[i], 128.0f, &lookCfg, glyphs);
                if (got) return got;
            }
            return nullptr;
        };
        const char* serifList[] = {
            "C:\\Windows\\Fonts\\pala.ttf",
            "C:\\Windows\\Fonts\\georgia.ttf",
            "C:\\Windows\\Fonts\\constan.ttf",
            "C:\\Windows\\Fonts\\times.ttf"
        };
        const char* boldList[] = {
            "C:\\Windows\\Fonts\\palab.ttf",
            "C:\\Windows\\Fonts\\georgiab.ttf",
            "C:\\Windows\\Fonts\\constanb.ttf",
            "C:\\Windows\\Fonts\\timesbd.ttf"
        };
        const char* sansList[] = {
            "C:\\Windows\\Fonts\\segoeuib.ttf",
            "C:\\Windows\\Fonts\\calibrib.ttf",
            "C:\\Windows\\Fonts\\arialbd.ttf"
        };
        const char* scriptList[] = {
            "C:\\Windows\\Fonts\\segoesc.ttf",
            "C:\\Windows\\Fonts\\MTCORSVA.TTF",
            "C:\\Windows\\Fonts\\ITCEDSCR.TTF",
            "C:\\Windows\\Fonts\\Gabriola.ttf",
            "C:\\Windows\\Fonts\\FREESCPT.TTF"
        };
        const char* serifHeList[] = {
            "C:\\Windows\\Fonts\\david.ttf",
            "C:\\Windows\\Fonts\\frank.ttf",
            "C:\\Windows\\Fonts\\times.ttf"
        };
        const char* boldHeList[] = {
            "C:\\Windows\\Fonts\\ahronbd.ttf",
            "C:\\Windows\\Fonts\\timesbd.ttf",
            "C:\\Windows\\Fonts\\arialbd.ttf"
        };
        const char* scriptHeList[] = {
            "C:\\Windows\\Fonts\\mriam.ttf",
            "C:\\Windows\\Fonts\\gisha.ttf",
            "C:\\Windows\\Fonts\\david.ttf"
        };
        titleSerif = addFace(serifList, 4, ranges);
        titleBold = addFace(boldList, 4, ranges);
        titleSans = addFace(sansList, 3, ranges);
        titleScript = addFace(scriptList, 5, ranges);
        titleSerifHe = addFace(serifHeList, 3, ranges);
        titleBoldHe = addFace(boldHeList, 3, ranges);
        titleScriptHe = addFace(scriptHeList, 3, ranges);
        const char* impactList[] = { "C:\\Windows\\Fonts\\impact.ttf" };
        const char* blackList[] = {
            "C:\\Windows\\Fonts\\ariblk.ttf",
            "C:\\Windows\\Fonts\\seguibl.ttf"
        };
        const char* monoList[] = {
            "C:\\Windows\\Fonts\\CascadiaMono.ttf",
            "C:\\Windows\\Fonts\\consolab.ttf",
            "C:\\Windows\\Fonts\\consola.ttf",
            "C:\\Windows\\Fonts\\courbd.ttf"
        };
        const char* markerList[] = {
            "C:\\Windows\\Fonts\\Inkfree.ttf",
            "C:\\Windows\\Fonts\\segoepr.ttf"
        };
        const char* comicList[] = {
            "C:\\Windows\\Fonts\\comicbd.ttf",
            "C:\\Windows\\Fonts\\comic.ttf",
            "C:\\Windows\\Fonts\\mvboli.ttf"
        };
        const char* printList[] = {
            "C:\\Windows\\Fonts\\segoeprb.ttf",
            "C:\\Windows\\Fonts\\segoepr.ttf"
        };
        const char* thinList[] = {
            "C:\\Windows\\Fonts\\segoeuil.ttf",
            "C:\\Windows\\Fonts\\calibril.ttf",
            "C:\\Windows\\Fonts\\corbel.ttf"
        };
        const char* futureList[] = {
            "C:\\Windows\\Fonts\\frahv.ttf",
            "C:\\Windows\\Fonts\\framd.ttf",
            "C:\\Windows\\Fonts\\tahomabd.ttf"
        };
        const char* roundList[] = {
            "C:\\Windows\\Fonts\\mvboli.ttf",
            "C:\\Windows\\Fonts\\comic.ttf"
        };
        const char* consoleList[] = {
            "C:\\Windows\\Fonts\\OCRAEXT.TTF",
            "C:\\Windows\\Fonts\\lucon.ttf",
            "C:\\Windows\\Fonts\\courbd.ttf"
        };
        titleMore[0] = addFace(impactList, 1, latinRanges);
        titleMore[1] = addFace(blackList, 2, latinRanges);
        titleMore[2] = addFace(monoList, 4, latinRanges);
        titleMore[3] = addFace(markerList, 2, latinRanges);
        titleMore[4] = addFace(comicList, 3, latinRanges);
        titleMore[5] = addFace(printList, 2, latinRanges);
        titleMore[6] = addFace(thinList, 3, latinRanges);
        titleMore[7] = addFace(futureList, 3, latinRanges);
        titleMore[8] = addFace(roundList, 2, latinRanges);
        titleMore[9] = addFace(consoleList, 3, latinRanges);
        const char* decoList[] = { "C:\\Windows\\Fonts\\BROADW.TTF", "C:\\Windows\\Fonts\\CASTELAR.TTF" };
        const char* playbillList[] = { "C:\\Windows\\Fonts\\PLAYBILL.TTF", "C:\\Windows\\Fonts\\HATTEN.TTF" };
        const char* jokermanList[] = { "C:\\Windows\\Fonts\\JOKERMAN.TTF", "C:\\Windows\\Fonts\\VINERITC.TTF" };
        const char* bubbleList[] = { "C:\\Windows\\Fonts\\RAVIE.TTF", "C:\\Windows\\Fonts\\GIGI.TTF" };
        const char* stencilList[] = { "C:\\Windows\\Fonts\\STENCIL.TTF", "C:\\Windows\\Fonts\\NIAGSOL.TTF" };
        const char* papyrusList[] = { "C:\\Windows\\Fonts\\PAPYRUS.TTF", "C:\\Windows\\Fonts\\PARCHM.TTF" };
        const char* blackletterList[] = { "C:\\Windows\\Fonts\\OLDEENGL.TTF", "C:\\Windows\\Fonts\\ITCBLKAD.TTF" };
        const char* vivaldiList[] = { "C:\\Windows\\Fonts\\VIVALDII.TTF", "C:\\Windows\\Fonts\\KUNSTLER.TTF" };
        const char* cooperList[] = { "C:\\Windows\\Fonts\\COOPBL.TTF", "C:\\Windows\\Fonts\\ELEPHNT.TTF" };
        const char* curlzList[] = { "C:\\Windows\\Fonts\\CURLZ___.TTF", "C:\\Windows\\Fonts\\PRISTINA.TTF" };
        const char* brushList[] = { "C:\\Windows\\Fonts\\MISTRAL.TTF", "C:\\Windows\\Fonts\\BRUSHSCI.TTF" };
        const char* chillerList[] = { "C:\\Windows\\Fonts\\CHILLER.TTF", "C:\\Windows\\Fonts\\RAGE.TTF" };
        const char* showcardList[] = { "C:\\Windows\\Fonts\\SHOWG.TTF", "C:\\Windows\\Fonts\\SNAP____.TTF" };
        const char* magnetoList[] = { "C:\\Windows\\Fonts\\MAGNETOB.TTF", "C:\\Windows\\Fonts\\FORTE.TTF" };
        const char* wideList[] = { "C:\\Windows\\Fonts\\LATINWD.TTF", "C:\\Windows\\Fonts\\COPRGTB.TTF" };
        titleMore[10] = addFace(decoList, 2, latinRanges);
        titleMore[11] = addFace(playbillList, 2, latinRanges);
        titleMore[12] = addFace(jokermanList, 2, latinRanges);
        titleMore[13] = addFace(bubbleList, 2, latinRanges);
        titleMore[14] = addFace(stencilList, 2, latinRanges);
        titleMore[15] = addFace(papyrusList, 2, latinRanges);
        titleMore[16] = addFace(blackletterList, 2, latinRanges);
        titleMore[17] = addFace(vivaldiList, 2, latinRanges);
        titleMore[18] = addFace(cooperList, 2, latinRanges);
        titleMore[19] = addFace(curlzList, 2, latinRanges);
        titleMore[20] = addFace(brushList, 2, latinRanges);
        titleMore[21] = addFace(chillerList, 2, latinRanges);
        titleMore[22] = addFace(showcardList, 2, latinRanges);
        titleMore[23] = addFace(magnetoList, 2, latinRanges);
        titleMore[24] = addFace(wideList, 2, latinRanges);
    }
    ImGui_ImplSDL2_InitForOpenGL(window, gl_context);
    ImGui_ImplOpenGL3_Init("#version 130");

    RefreshAllLooks();
    LoadTitleFav();

    bool running = true;
    SDL_Event event;
    int topClip = -1;
    int driveClip = -1;
    int previewPlate = -1;

    while (running) {
        while (SDL_PollEvent(&event)) {
            ImGui_ImplSDL2_ProcessEvent(&event);
            if (event.type == SDL_QUIT) running = false;
            if (event.type == SDL_KEYDOWN) {
                if (event.key.keysym.sym == SDLK_SPACE && !event.key.repeat && !io.WantTextInput && !subEditorOpen) {
#ifdef HAVE_FFMPEG
                    if (!gExport.active) SetPlaying(!isPlaying);
#else
                    isPlaying = !isPlaying;
#endif
                }
                if (event.key.keysym.sym == SDLK_c && !event.key.repeat && !io.WantTextInput) {
                    if (selectedBus >= 0) SplitBusAt(currentTime);
                    else SplitSelected();
                }
                if (event.key.keysym.sym == SDLK_s && !event.key.repeat && !io.WantTextInput && busHover) {
                    float st = SnapTime(-1, busHoverTime);
                    AddBusSegment(st, 5.0f);
                }
                if ((event.key.keysym.sym == SDLK_i) && !event.key.repeat && !io.WantTextInput && !subEditorOpen && !(SDL_GetModState() & KMOD_CTRL))
                    ImportFiles(hwnd);
                if (event.key.keysym.sym == SDLK_z && (event.key.keysym.mod & KMOD_CTRL) && !(event.key.keysym.mod & KMOD_SHIFT) && !io.WantTextInput)
                    undoRequest++;
                if ((event.key.keysym.sym == SDLK_DELETE || event.key.keysym.sym == SDLK_BACKSPACE) && !io.WantTextInput) {
                    bool clipsOn = selectedClip >= 0 || !selection.empty();
                    bool subsOn = selectedSub >= 0 || !subSelection.empty();
                    if (selectedFx >= 0 && selectedFx < (int)clips.size() && FxKnownClip(selectedFx)) {
                        clips[selectedFx].fxOut.clear();
                        clips[selectedFx].fxDur = 0;
                        selectedFx = -1;
                        previewStatus = "Transition removed";
                    } else if (selectedBus >= 0 && selectedBus < (int)bus.size()) {
                        bus.erase(bus.begin() + selectedBus);
                        if (contextBus == selectedBus) contextBus = -1;
                        else if (contextBus > selectedBus) contextBus--;
                        selectedBus = -1;
                        draggingBus = -1;
                        trimmingBus = -1;
                    } else if (!mediaSel.empty()) {
                        DeleteSelectedMedia();
                    } else if (!clipsOn && !subsOn && selectedTitle >= 0 && selectedTitle < (int)titles.size()) {
                        titles.erase(titles.begin() + selectedTitle);
                        if (animTitle == selectedTitle) animTitle = -1;
                        else if (animTitle > selectedTitle) animTitle--;
                        selectedTitle = -1;
                        titleEditorOpen = false;
                        titleEditId = -1;
                        draggingTitle = -1;
                        trimmingTitle = -1;
                        titlePosDrag = false;
                    } else if (!clipsOn && !subsOn && gOverlaySel >= 0 && gOverlaySel < (int)gOverlays.size()) {
                        DeleteOverlayIndex(gOverlaySel);
                    } else if (clipsOn || subsOn) {
                        if (clipsOn) {
                        std::vector<int> kill = selection;
                        if (selectedClip >= 0) kill.push_back(selectedClip);
                        std::sort(kill.begin(), kill.end());
                        kill.erase(std::unique(kill.begin(), kill.end()), kill.end());
                        for (int n = (int)kill.size() - 1; n >= 0; --n) {
                            int id = kill[n];
                            if (id < 0 || id >= (int)clips.size()) continue;
                            if (fxEdit == id) fxEdit = -1;
                            else if (fxEdit > id) fxEdit--;
                            if (selectedFx == id) selectedFx = -1;
                            else if (selectedFx > id) selectedFx--;
                            if (contextClip == id) contextClip = -1;
                            else if (contextClip > id) contextClip--;
                            clips.erase(clips.begin() + id);
                        }
                        selectedClip = -1;
                        selection.clear();
                        clipFxOpen = false;
                        clipFxClip = -1;
                        maskOpen = false;
                        maskClip = -1;
                        maskDrag = 0;
#ifdef HAVE_FFMPEG
                        playingClip = -1;
                        playingClipB = -1;
                        nextClipIdx = -1;
#endif
                        draggingClip = -1;
                        trimmingClip = -1;
                        dragVolClip = -1;
                        }
                        if (subsOn) {
                        std::vector<int> kill = subSelection;
                        if (selectedSub >= 0) kill.push_back(selectedSub);
                        std::sort(kill.begin(), kill.end());
                        kill.erase(std::unique(kill.begin(), kill.end()), kill.end());
                        for (int n = (int)kill.size() - 1; n >= 0; --n) {
                            int id = kill[n];
                            if (id < 0 || id >= (int)subs.size()) continue;
                            subs.erase(subs.begin() + id);
                            if (editingSub == id) { editingSub = -1; subEditorOpen = false; }
                            else if (editingSub > id) editingSub--;
                            if (draggingSub == id) draggingSub = -1;
                            else if (draggingSub > id) draggingSub--;
                            if (trimmingSub == id) trimmingSub = -1;
                            else if (trimmingSub > id) trimmingSub--;
                        }
                        selectedSub = -1;
                        subSelection.clear();
                        if (editingSub < 0 || editingSub >= (int)subs.size()) {
                            editingSub = -1;
                            subEditorOpen = false;
                        }
                        }
                        ClearGroupDrag();
                    }
                }
            }
        }

        thumbBlits.clear();
        fxOther = -1;
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();
        if (!ImGui::IsMouseDown(0)) panelPointerLock = false;
        uiShield.on = false;
        openedPanelThisFrame = false;
        if (fontAtlas.empty() && ImGui::GetIO().Fonts->TexPixelsAlpha8 && ImGui::GetIO().Fonts->TexWidth > 1) {
            fontAtlasW = ImGui::GetIO().Fonts->TexWidth;
            fontAtlasH = ImGui::GetIO().Fonts->TexHeight;
            const unsigned char* px = ImGui::GetIO().Fonts->TexPixelsAlpha8;
            fontAtlas.assign(px, px + (size_t)fontAtlasW * fontAtlasH);
        }

        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(io.DisplaySize);
        ImGui::Begin("Editor", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoBringToFrontOnFocus);

        if (ImGui::BeginMenuBar()) {
        if (ImGui::BeginMenu("Project")) {
            if (ImGui::MenuItem("New")) {
                ClearProject();
                previewStatus = "New project";
            }
            if (ImGui::MenuItem("Save")) {
                std::string p = SaveDialog(hwnd, "DaniWorlds Project (*.dwp)\0*.dwp\0", "dwp", "Save Project");
                if (!p.empty()) previewStatus = SaveProject(p) ? "Project saved" : "Save failed";
            }
            if (ImGui::MenuItem("Load")) {
                std::string p = OpenDialog(hwnd, "DaniWorlds Project (*.dwp)\0*.dwp\0", "Load Project");
                if (!p.empty()) previewStatus = LoadProject(p) ? "Project loaded" : "Load failed";
            }
            ImGui::Separator();
            if (ImGui::BeginMenu("Add")) {
                if (ImGui::MenuItem("Audio Channel", nullptr, false, gExtraAudio < 5)) {
                    gExtraAudio++;
                    previewStatus = "Audio channel added";
                }
                if (ImGui::MenuItem("Green Screen Channel", nullptr, false, gExtraGs < 5)) {
                    gExtraGs++;
                    previewStatus = "Green screen channel added";
                }
                if (ImGui::MenuItem("FX Channel", nullptr, false, gExtraFx < 5)) {
                    gExtraFx++;
                    previewStatus = "FX channel added";
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Export")) requestExport = true;
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Edit")) {
            if (ImGui::MenuItem("Undo", "Ctrl+Z", false, !undoStack.empty() || undoGesture)) undoRequest++;
            if (ImGui::MenuItem("Import")) ImportFiles(hwnd);
            if (ImGui::MenuItem(asrOn ? "Stop subs" : "Auto subs")) {
                if (asrOn) {
                    asrOn = false;
                    AsrClose();
                    previewStatus = "Subtitles cancelled";
                } else {
                    asrEnd = ProjectEnd();
                    if (asrEnd < 0.3) previewStatus = "Nothing to transcribe";
                    else {
                        SetPlaying(false);
                        asrPcm.clear();
                        asrSegs.clear();
                        asrCursor = 0;
                        asrChunk = 0;
                        asrPhase = 0;
                        asrOn = true;
                        AsrLogReset();
                        previewStatus = "Preparing subtitles. Log: asr.log";
                    }
                }
            }
            ImGui::SetNextItemWidth(120);
            ImGui::Combo("Language", &asrLang, "Hebrew\0English\0");
            if (ImGui::MenuItem("Export SRT")) {
                if (subs.empty()) previewStatus = "No subtitles";
                else {
                    std::string p = SaveDialog(hwnd, "Subtitles (*.srt)\0*.srt\0", "srt", "Export Subtitles");
                    previewStatus = (!p.empty() && WriteSrt(p)) ? "SRT saved" : (p.empty() ? "SRT cancelled" : "SRT failed");
                }
            }
            ImGui::Separator();
            if (ImGui::MenuItem(snapEnabled ? "Snap ON" : "Snap OFF")) snapEnabled = !snapEnabled;
            if (ImGui::MenuItem("RIFE", nullptr, &exRife)) {}
            ImGui::EndMenu();
        }
        ImGui::EndMenuBar();
        }

        float availY = ImGui::GetContentRegionAvail().y;
        float tlH = 26.0f + 58.0f + 42.0f * (1.0f + (float)gExtraFx) + 120.0f * (1.0f + (float)gExtraGs) + 42.0f + 42.0f + 120.0f * (6.0f + (float)gExtraAudio) + 72.0f;
        if (tlH > availY * 0.50f) tlH = availY * 0.50f;
        float topH = availY - tlH - 4.0f;
        if (topH < 220.0f) topH = 220.0f;

        ImGui::BeginChild("Media", ImVec2(io.DisplaySize.x * 0.26f, topH), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        if (ImGui::BeginTabBar("LibraryTabs", ImGuiTabBarFlags_FittingPolicyResizeDown)) {
        if (ImGui::BeginTabItem("Media")) {
        ImGui::BeginChild("libmedia", ImVec2(0, 0), false);
        ImVec2 mediaClip0 = ImGui::GetWindowPos();
        ImVec2 mediaClip1(mediaClip0.x + ImGui::GetWindowSize().x, mediaClip0.y + ImGui::GetWindowSize().y);
        float gap = 6.0f;
        float cellW = std::max(70.0f, (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
        float thumbH = cellW * 9.0f / 16.0f;
        int shown = 0;
        for (int i = 0; i < (int)media.size(); i++) {
            const auto& m = media[i];
            if (IsSolidPath(m.path)) continue;
            if (shown % 3 != 0) ImGui::SameLine(0, gap);
            shown++;
            ImGui::PushID(i);
            ImGui::BeginGroup();
            ImGui::InvisibleButton("##dragitem", ImVec2(cellW, thumbH));
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImVec2 p0 = ImGui::GetItemRectMin();
            ImVec2 p1 = ImGui::GetItemRectMax();
            bool vis = p1.y > mediaClip0.y && p0.y < mediaClip1.y && p1.x > mediaClip0.x && p0.x < mediaClip1.x;
            if (m.thumb && vis)
                DrawThumb(dl, p0, p1, mediaClip0, mediaClip1, m.thumb, m.thumbW, m.thumbH);
            else if (vis)
                DrawPlaceholder(dl, p0, p1, m);
            if (std::find(mediaSel.begin(), mediaSel.end(), i) != mediaSel.end())
                dl->AddRect(p0, p1, IM_COL32(255, 210, 60, 255), 2.0f, 0, 2.0f);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + cellW);
            ImGui::TextUnformatted(m.name.c_str());
            ImGui::Text("%.1fs %s", m.duration, m.type.c_str());
            ImGui::PopTextWrapPos();
            ImGui::EndGroup();
            ImVec2 g0 = ImGui::GetItemRectMin();
            ImVec2 g1 = ImGui::GetItemRectMax();
            if (ImGui::IsMouseHoveringRect(g0, g1) && ImGui::IsMouseClicked(0) && !ImGui::IsMouseDragging(0)) {
                selectedClip = -1;
                selection.clear();
                contextClip = -1;
                selectedBus = -1;
                selectedSub = -1;
                subSelection.clear();
                gOverlaySel = -1;
                selectedTitle = -1;
                titleEditorOpen = false;
                if (ImGui::GetIO().KeyShift) {
                    auto it = std::find(mediaSel.begin(), mediaSel.end(), i);
                    if (it == mediaSel.end()) mediaSel.push_back(i);
                    else mediaSel.erase(it);
                } else {
                    mediaSel.clear();
                    mediaSel.push_back(i);
                }
            }
            if (ImGui::IsMouseHoveringRect(g0, g1) && ImGui::IsMouseClicked(1)) {
                selectedClip = -1;
                selection.clear();
                contextClip = -1;
                selectedBus = -1;
                selectedSub = -1;
                subSelection.clear();
                gOverlaySel = -1;
                selectedTitle = -1;
                titleEditorOpen = false;
                mediaSel.clear();
                mediaSel.push_back(i);
                floatMedia = i;
                floatMediaOpen = true;
                libPlayId = -1;
            }
            if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID | ImGuiDragDropFlags_SourceNoPreviewTooltip)) {
                ImGui::SetDragDropPayload("MEDIA", &i, sizeof(int));
                ImGui::EndDragDropSource();
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Effects")) {
            ImGui::TextDisabled("Drag onto the FX lane or onto a video");
            EnsureFxPlate();
            OverlayPreviewTick((float)ImGui::GetTime());
            ImGui::BeginChild("libfx", ImVec2(0, 0), false);
            ImVec2 mediaClip0 = ImGui::GetWindowPos();
            ImVec2 mediaClip1(mediaClip0.x + ImGui::GetWindowSize().x, mediaClip0.y + ImGui::GetWindowSize().y);
            float gap = 6.0f;
            float cellW = std::max(70.0f, (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
            float thumbH = cellW * 9.0f / 16.0f;
            static const int fxOrder[] = {
                29, 28, 26, 27,
                19, 20, 21, 22, 23, 24, 25, 3, 4,
                0, 1, 2, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18
            };
            int nOrder = (int)(sizeof(fxOrder) / sizeof(fxOrder[0]));
            int nKind = OverlayKindCount();
            for (int slot = 0; slot < nKind; slot++) {
                int i = slot < nOrder ? fxOrder[slot] : slot;
                if (slot % 3 != 0) ImGui::SameLine(0, gap);
                ImGui::PushID(1000 + i);
                ImGui::BeginGroup();
                ImGui::InvisibleButton("##fxcard", ImVec2(cellW, thumbH));
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImVec2 p0 = ImGui::GetItemRectMin();
                ImVec2 p1 = ImGui::GetItemRectMax();
                bool vis = p1.y > mediaClip0.y && p0.y < mediaClip1.y && p1.x > mediaClip0.x && p0.x < mediaClip1.x;
                unsigned int pv = OverlayPreviewTex(i);
                if (vis && pv) {
                    dl->AddRectFilled(p0, p1, IM_COL32(8, 8, 10, 255), 2.0f);
                    DrawThumb(dl, p0, p1, mediaClip0, mediaClip1, (GLuint)pv, OverlayPreviewW(), OverlayPreviewH());
                    dl->AddRect(p0, p1, IM_COL32(80, 80, 90, 255), 2.0f);
                } else if (vis) DrawFxIcon(dl, p0, p1, i);
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + cellW);
                ImGui::TextUnformatted(OverlayKindName(i));
                ImGui::PopTextWrapPos();
                ImGui::EndGroup();
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                    int kind = i;
                    ImGui::SetDragDropPayload("FXKIND", &kind, sizeof(int));
                    ImGui::TextUnformatted(OverlayKindName(kind));
                    ImGui::EndDragDropSource();
                }
                ImGui::PopID();
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Solids")) {
            EnsureSolidThumbs();
            ImGui::TextDisabled("Drag onto a video track");
            ImGui::BeginChild("libsolids", ImVec2(0, 0), false);
            float gap = 6.0f;
            float cellW = std::max(70.0f, (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
            float thumbH = cellW * 9.0f / 16.0f;
            for (int k = 0; k < 4; k++) {
                if (k % 3 != 0) ImGui::SameLine(0, gap);
                ImGui::PushID(5000 + k);
                ImGui::BeginGroup();
                ImGui::InvisibleButton("##solid", ImVec2(cellW, thumbH));
                ImDrawList* sdl = ImGui::GetWindowDrawList();
                ImVec2 sp0 = ImGui::GetItemRectMin();
                ImVec2 sp1 = ImGui::GetItemRectMax();
                if (gSolidTex[k]) DrawThumb(sdl, sp0, sp1, sp0, sp1, gSolidTex[k], 320, 180);
                ImGui::TextUnformatted(kSolidName[k]);
                ImGui::TextUnformatted("Solid");
                ImGui::EndGroup();
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID | ImGuiDragDropFlags_SourceNoPreviewTooltip)) {
                    int kind = k;
                    ImGui::SetDragDropPayload("SOLID", &kind, sizeof(int));
                    ImGui::EndDragDropSource();
                }
                ImGui::PopID();
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Transitions")) {
            ImGui::TextDisabled("Shift-click two overlapping clips, then drag");
            EnsureTransPlates();
            ImGui::BeginChild("libtrans", ImVec2(0, 0), false, ImGuiWindowFlags_AlwaysVerticalScrollbar);
            ImVec2 transClip0 = ImGui::GetWindowPos();
            ImVec2 transClip1(transClip0.x + ImGui::GetWindowSize().x, transClip0.y + ImGui::GetWindowSize().y);
            float gap = 6.0f;
            float cellW = std::max(70.0f, (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
            float thumbH = cellW * 9.0f / 16.0f;
            for (int i = 0; i < FxCount(); i++) {
                ClipEffect* fx = FxAt(i);
                if (!fx) continue;
                if (i % 3 != 0) ImGui::SameLine(0, gap);
                ImGui::PushID(7000 + i);
                ImGui::BeginGroup();
                ImGui::InvisibleButton("##tr", ImVec2(cellW, thumbH));
                ImDrawList* xdl = ImGui::GetWindowDrawList();
                ImVec2 tp0 = ImGui::GetItemRectMin();
                ImVec2 tp1 = ImGui::GetItemRectMax();
                bool vis = tp1.y > transClip0.y && tp0.y < transClip1.y && tp1.x > transClip0.x && tp0.x < transClip1.x;
                if (vis) DrawTransitionCard(xdl, tp0, tp1, fx->id());
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + cellW);
                ImGui::TextUnformatted(fx->label());
                ImGui::PopTextWrapPos();
                ImGui::EndGroup();
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                    ImGui::SetDragDropPayload("TRANS", &i, sizeof(int));
                    ImGui::TextUnformatted(fx->label());
                    ImGui::EndDragDropSource();
                }
                ImGui::PopID();
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Animation")) {
            ImGui::TextDisabled("Drag onto a clip or a title");
            ImGui::BeginChild("libanim", ImVec2(0, 0), false, ImGuiWindowFlags_AlwaysVerticalScrollbar);
            float gap = 6.0f;
            float cellW = std::max(70.0f, (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
            float thumbH = cellW * 9.0f / 16.0f;
            for (int i = 0; i < kAnimCount; i++) {
                if (i % 3 != 0) ImGui::SameLine(0, gap);
                ImGui::PushID(9000 + i);
                ImGui::BeginGroup();
                ImGui::InvisibleButton("##anim", ImVec2(cellW, thumbH));
                DrawAnimCard(ImGui::GetWindowDrawList(), ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), i);
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + cellW);
                ImGui::TextUnformatted(AnimName(i));
                ImGui::PopTextWrapPos();
                ImGui::EndGroup();
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                    ImGui::SetDragDropPayload("ANIM", &i, sizeof(int));
                    ImGui::TextUnformatted(AnimName(i));
                    ImGui::EndDragDropSource();
                }
                ImGui::PopID();
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Titles")) {
            ImGui::TextDisabled("Drag onto the TEXT lane. Click the star to favorite.");
            ImGui::BeginChild("libtitles", ImVec2(0, 0), false, ImGuiWindowFlags_AlwaysVerticalScrollbar);
            float gap = 6.0f;
            float cellW = std::max(70.0f, (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
            float thumbH = cellW * 9.0f / 16.0f;
            auto drawTitleCell = [&](int i, int slot, int idBase) {
                if (slot % 3 != 0) ImGui::SameLine(0, gap);
                ImGui::PushID(idBase + i);
                ImGui::BeginGroup();
                ImGui::InvisibleButton("##titlecard", ImVec2(cellW, thumbH));
                bool pressed = ImGui::IsItemClicked(ImGuiMouseButton_Left);
                ImVec2 c0 = ImGui::GetItemRectMin();
                ImVec2 c1 = ImGui::GetItemRectMax();
                ImDrawList* tdl = ImGui::GetWindowDrawList();
                DrawTitleCard(tdl, c0, c1, i);
                ImVec2 starC(c1.x - 16.0f, c0.y + 16.0f);
                ImVec2 mpos = ImGui::GetIO().MousePos;
                float sdx = mpos.x - starC.x;
                float sdy = mpos.y - starC.y;
                bool onStar = ImGui::IsItemHovered() && (sdx * sdx + sdy * sdy) <= 16.0f * 16.0f;
                if (pressed && onStar) ToggleTitleFav(i);
                bool on = TitleFavOn(i);
                tdl->AddCircleFilled(starC, 13.0f, IM_COL32(6, 6, 10, 235));
                tdl->AddCircle(starC, 13.0f, on ? IM_COL32(255, 210, 70, 255) : IM_COL32(255, 255, 255, 180), 0, 1.5f);
                DrawFavStar(tdl, starC, 8.0f, on);
                if (on) tdl->AddRect(c0, c1, IM_COL32(255, 196, 64, 255), 2.0f, 0, 3.0f);
                if (onStar) ImGui::SetTooltip(on ? "Remove favorite" : "Favorite");
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + cellW);
                ImGui::TextUnformatted(TitleKindName(i));
                ImGui::PopTextWrapPos();
                ImGui::EndGroup();
                if (!onStar && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                    ImGui::SetDragDropPayload("TITLE", &i, sizeof(int));
                    ImGui::TextUnformatted(TitleKindName(i));
                    ImGui::EndDragDropSource();
                }
                ImGui::PopID();
            };
            int favs[160];
            int favN = 0;
            for (int i = 0; i < kTitleKinds && favN < 160; i++)
                if (TitleFavOn(i)) favs[favN++] = i;
            if (favN > 0) {
                ImGui::TextUnformatted("Favorites");
                for (int n = 0; n < favN; n++) drawTitleCell(favs[n], n, 8100);
                ImGui::Separator();
            }
            for (int i = 0; i < kTitleKinds; i++) drawTitleCell(i, i, 9100);
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Masking")) {
            ImGui::TextDisabled("Drag onto a video. Outside the shape is clear.");
            ImGui::BeginChild("libmask", ImVec2(0, 0), false, ImGuiWindowFlags_AlwaysVerticalScrollbar);
            float gap = 6.0f;
            float cellW = std::max(70.0f, (ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
            float thumbH = cellW * 9.0f / 16.0f;
            for (int kind = 0; kind < MaskShapeCount(); kind++) {
                if (kind % 3 != 0) ImGui::SameLine(0, gap);
                ImGui::PushID(7000 + kind);
                ImGui::BeginGroup();
                ImGui::InvisibleButton("##maskcard", ImVec2(cellW, thumbH));
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImVec2 p0 = ImGui::GetItemRectMin();
                ImVec2 p1 = ImGui::GetItemRectMax();
                dl->AddRectFilled(p0, p1, IM_COL32(16, 16, 20, 255), 2.0f);
                GLuint atlas = MaskAtlasTex();
                if (atlas) {
                    float u0 = (kind % 8) / 8.0f;
                    float v0 = (kind / 8) / 4.0f;
                    dl->AddImage((ImTextureID)(intptr_t)atlas, p0, p1, ImVec2(u0, v0), ImVec2(u0 + 0.125f, v0 + 0.25f));
                }
                dl->AddRect(p0, p1, IM_COL32(90, 90, 100, 255), 2.0f);
                ImGui::TextUnformatted(MaskName(kind));
                ImGui::EndGroup();
                if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
                    ImGui::SetDragDropPayload("MASK", &kind, sizeof(int));
                    ImGui::TextUnformatted(MaskName(kind));
                    ImGui::EndDragDropSource();
                }
                ImGui::PopID();
            }
            ImGui::EndChild();
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
        }
        ImGui::EndChild();

        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::BeginChild("Preview", ImVec2(0, topH - 46), true);
        previewPanelMin = ImGui::GetWindowPos();
        previewPanelMax = ImVec2(previewPanelMin.x + ImGui::GetWindowSize().x, previewPanelMin.y + ImGui::GetWindowSize().y);
        ImGui::Text("Preview | %s", previewStatus.c_str());
        ImVec2 avail = ImGui::GetContentRegionAvail();
        ImGui::InvisibleButton("prev", ImVec2(avail.x, std::max(10.0f, avail.y - 8)));
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 p0 = ImGui::GetItemRectMin();
        ImVec2 p1 = ImGui::GetItemRectMax();
        dl->AddRectFilled(p0, p1, IM_COL32(0, 0, 0, 255));
        previewMin = p0;
        previewMax = p1;
        FitAspectBox(p0, p1, AspectValue(exAspect), previewFrameMin, previewFrameMax);
        previewFrameValid = true;
        dl->AddRect(previewFrameMin, previewFrameMax, IM_COL32(230, 230, 230, 255), 0.0f, 0, 2.0f);
        if (ImGui::IsMouseDown(0)) CaptureUiShield();
        if (TimelinePointerBusy()) {
            ovDragMode = 0;
            ovDragIndex = -1;
            xformDrag = 0;
            maskDrag = 0;
            CenterDragStop();
        } else if (ovDragMode == 0 || !ImGui::IsMouseDown(0)) {
            if (!ImGui::IsMouseDown(0)) { ovDragMode = 0; ovDragIndex = -1; xformDrag = 0; maskDrag = 0; CenterDragStop(); }
        }
        if (!xformOpen) {
            xformDrag = 0;
            if (centerDragKind == 1) CenterDragStop();
        }
        bool titleOwnsPreview = selectedTitle >= 0 && selectedTitle < (int)titles.size();
        if (!titleOwnsPreview && !TimelinePointerBusy() && ImGui::IsMouseClicked(0) && ovDragMode == 0 && xformDrag == 0) {
            ImVec2 m = ImGui::GetMousePos();
            if (m.x >= previewFrameMin.x && m.y >= previewFrameMin.y && m.x <= previewFrameMax.x && m.y <= previewFrameMax.y) {
                bool clipOwns = selectedClip >= 0 || !selection.empty();
                for (int i = (int)gOverlays.size() - 1; i >= 0; --i) {
                    if (gOverlaySel >= 0 && i != gOverlaySel) continue;
                    if (clipOwns && gOverlaySel != i) continue;
                    const OverlayFx& o = gOverlays[i];
                    if (currentTime < o.start || currentTime >= o.start + o.duration) continue;
                    float ax, ay, bx, by;
                    OverlayBox(o, previewFrameMin.x, previewFrameMin.y, previewFrameMax.x, previewFrameMax.y, ax, ay, bx, by, currentTime);
                    float hx = (ax + bx) * 0.5f;
                    float hy = ay + 16.0f;
                    if (std::fabs(m.x - hx) < 10.0f && std::fabs(m.y - hy) < 10.0f) { FocusOverlay(i); ovDragMode = 3; ovDragIndex = i; break; }
                    if (std::fabs(m.x - bx) < 12.0f && std::fabs(m.y - by) < 12.0f) { FocusOverlay(i); ovDragMode = 2; ovDragIndex = i; break; }
                    if (m.x >= ax && m.x <= bx && m.y >= ay && m.y <= by) { FocusOverlay(i); ovDragMode = 1; ovDragIndex = i; break; }
                }
#ifdef HAVE_FFMPEG
                bool xformOwns = xformClip == selectedClip || IsSelected(xformClip);
                if (ovDragMode == 0 && xformOpen && xformOwns && XformOnScreen(xformClip, topClip, previewPlate)) {
                    int hit = HitXform(xformClip, topClip, m);
                    if (hit) xformDrag = hit;
                }
                bool maskOwns = maskClip == selectedClip || IsSelected(maskClip);
                if (ovDragMode == 0 && xformDrag == 0 && maskOpen && maskOwns && maskClip >= 0 && maskClip < (int)clips.size() && !clips[maskClip].masks.empty())
                    maskDrag = 1;
#endif
            }
        } else if (!titleOwnsPreview && !TimelinePointerBusy() && ovDragMode && ImGui::IsMouseDown(0) && ovDragIndex >= 0 && ovDragIndex < (int)gOverlays.size()) {
            OverlayFx& o = gOverlays[ovDragIndex];
            float fw = std::max(1.0f, previewFrameMax.x - previewFrameMin.x);
            float fh = std::max(1.0f, previewFrameMax.y - previewFrameMin.y);
            ImGuiIO& pio = ImGui::GetIO();
            bool capture = o.rec && isPlaying;
            float local = currentTime - o.start;
            float x = o.x, y = o.y, sc = o.scale, rot = o.rot;
            if (capture) {
                x = OverlaySample(o.anim[0], local, o.holdOn[0] ? o.hold[0] : o.x);
                y = OverlaySample(o.anim[1], local, o.holdOn[1] ? o.hold[1] : o.y);
                sc = OverlaySample(o.anim[2], local, o.holdOn[2] ? o.hold[2] : o.scale);
                rot = OverlaySample(o.anim[3], local, o.holdOn[3] ? o.hold[3] : o.rot);
            }
            float bx = x, by = y, bs = sc, br = rot;
            if (ovDragMode == 1) {
                if (centerDragKind != 2 || centerDragId != ovDragIndex) {
                    centerDragKind = 2;
                    centerDragId = ovDragIndex;
                    centerRawX = x;
                    centerRawY = y;
                }
                centerRawX += pio.MouseDelta.x / (fw * 0.5f);
                centerRawY += pio.MouseDelta.y / (fh * 0.5f);
                if (centerRawX < -1.2f) centerRawX = -1.2f;
                if (centerRawX > 1.2f) centerRawX = 1.2f;
                if (centerRawY < -1.2f) centerRawY = -1.2f;
                if (centerRawY > 1.2f) centerRawY = 1.2f;
                bool hitX = false, hitY = false;
                x = CenterSnapZero(centerRawX, fw, hitX);
                y = CenterSnapZero(centerRawY, fh, hitY);
                CenterGuideSet(hitX, hitY);
            } else if (ovDragMode == 2) {
                sc += (pio.MouseDelta.x + pio.MouseDelta.y) / std::max(40.0f, fw * 0.25f);
            } else if (ovDragMode == 3) {
                float cx = (previewFrameMin.x + previewFrameMax.x) * 0.5f + x * fw * 0.5f;
                float cy = (previewFrameMin.y + previewFrameMax.y) * 0.5f + y * fh * 0.5f;
                float a0 = std::atan2((pio.MousePos.y - pio.MouseDelta.y) - cy, (pio.MousePos.x - pio.MouseDelta.x) - cx);
                float a1 = std::atan2(pio.MousePos.y - cy, pio.MousePos.x - cx);
                rot += (a1 - a0) * 57.2957795f;
            }
            if (x < -1.2f) x = -1.2f;
            if (x > 1.2f) x = 1.2f;
            if (y < -1.2f) y = -1.2f;
            if (y > 1.2f) y = 1.2f;
            if (sc < 0.15f) sc = 0.15f;
            if (sc > 4.0f) sc = 4.0f;
            o.x = x;
            o.y = y;
            o.scale = sc;
            o.rot = rot;
            bool moved = std::fabs(pio.MouseDelta.x) + std::fabs(pio.MouseDelta.y) > 0.01f;
            if (capture && moved) {
                if (ovDragMode == 1) {
                    OverlayWrite(o, 0, bx, o.x, currentTime);
                    OverlayWrite(o, 1, by, o.y, currentTime);
                } else if (ovDragMode == 2) OverlayWrite(o, 2, bs, o.scale, currentTime);
                else if (ovDragMode == 3) OverlayWrite(o, 3, br, o.rot, currentTime);
            }
        }
#ifdef HAVE_FFMPEG
        else if (!titleOwnsPreview && !TimelinePointerBusy() && maskOpen && maskDrag && ImGui::IsMouseDown(0)
                 && maskClip >= 0 && maskClip < (int)clips.size() && !clips[maskClip].masks.empty()) {
            if (maskWhich < 0 || maskWhich >= (int)clips[maskClip].masks.size()) maskWhich = 0;
            ClipMask& m = clips[maskClip].masks[maskWhich];
            float fw = std::max(1.0f, previewFrameMax.x - previewFrameMin.x);
            float fh = std::max(1.0f, previewFrameMax.y - previewFrameMin.y);
            ImGuiIO& pio = ImGui::GetIO();
            m.x += pio.MouseDelta.x / (fw * 0.5f);
            m.y += pio.MouseDelta.y / (fh * 0.5f);
            if (m.x < -1.5f) m.x = -1.5f;
            if (m.x > 1.5f) m.x = 1.5f;
            if (m.y < -1.5f) m.y = -1.5f;
            if (m.y > 1.5f) m.y = 1.5f;
        }
        else if (!titleOwnsPreview && !TimelinePointerBusy() && xformOpen && xformDrag && ImGui::IsMouseDown(0)) {
            DragXform(xformClip, topClip);
        }
#endif

        RoutePreviewClip(currentTime, topClip, previewPlate, driveClip);
        if (driveClip >= 0) EnsurePlayerForClip(driveClip);
        else {
            dl->AddText(ImVec2(p0.x + 12, p0.y + 12), IM_COL32(140, 140, 140, 255), "No video on timeline");
            previewStatus = "No video";
        }
        ImGui::EndChild();

        float rowX = ImGui::GetCursorPosX();
        float rowW = ImGui::GetContentRegionAvail().x;
        if (PreviewSizeButton("cinema", previewCinema)) {
            previewCinema = !previewCinema;
            if (previewCinema) cinemaArm = ImGui::GetFrameCount();
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(previewCinema ? "Close large preview" : "Large preview");
        ImGui::SameLine();
        {
            float buttonsW = 40.0f * 5.0f + ImGui::GetStyle().ItemSpacing.x * 4.0f;
            float comboW = 92.0f;
            float left = (rowW - comboW - 12.0f - buttonsW) * 0.5f;
            if (left < 46.0f) left = 46.0f;
            ImGui::SetCursorPosX(rowX + left);
        }
        DrawPlaybackButtons();
        ImGui::SameLine();
        {
            float zoomW = 130.0f;
            float comboW = 92.0f;
            float need = zoomW + comboW + 8.0f;
            float avail = ImGui::GetContentRegionAvail().x;
            if (avail > need) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - need);
            float contentEnd = 8.0f;
            for (const auto& c : clips) contentEnd = std::max(contentEnd, c.startTime + c.duration);
            for (const auto& b : bus) contentEnd = std::max(contentEnd, b.start + b.duration);
            for (const auto& s : subs) contentEnd = std::max(contentEnd, s.start + s.duration);
            for (const auto& card : titles) contentEnd = std::max(contentEnd, card.start + card.duration);
            for (const auto& o : gOverlays) contentEnd = std::max(contentEnd, o.start + o.duration);
            float span = contentEnd * 1.20f;
            float viewW = tlViewW - 62.0f;
            if (viewW < 160.0f) viewW = 160.0f;
            float fit = viewW / std::max(1.0f, span);
            if (fit < 1.0f) fit = 1.0f;
            if (fit > 80.0f) fit = 80.0f;
            float zmin = std::min(fit, pixelsPerSecond);
            float zmax = std::max(240.0f, pixelsPerSecond);
            ImGui::SetNextItemWidth(zoomW);
            ImGui::SliderFloat("##tlzoom", &pixelsPerSecond, zmin, zmax, "%.0f");
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Zoom");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(comboW);
            const char* aspectLabel = "16:9";
            if (exAspect == 1) aspectLabel = "9:16";
            else if (exAspect == 2) aspectLabel = "1:1";
            else if (exAspect == 3) aspectLabel = "4:3";
            else if (exAspect == 4) aspectLabel = "3:4";
            if (ImGui::BeginCombo("##previewaspect", aspectLabel)) {
                const char* names[] = {"16:9", "9:16", "1:1", "4:3", "3:4"};
                for (int i = 0; i < 5; i++) {
                    if (ImGui::Selectable(names[i], exAspect == i) && exAspect != i) {
                        exAspect = i;
                        RefitAutoGsImages();
                        SplitLongSubs();
                    }
                }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Preview and export aspect");
        }
        ImGui::EndGroup();

        float tlSeconds = 600.0f;
        for (const auto& c : clips)
            tlSeconds = std::max(tlSeconds, c.startTime + c.duration + 90.0f);
        for (const auto& b : bus)
            tlSeconds = std::max(tlSeconds, b.start + b.duration + 30.0f);
        for (const auto& s : subs)
            tlSeconds = std::max(tlSeconds, s.start + s.duration + 30.0f);
        for (const auto& card : titles)
            tlSeconds = std::max(tlSeconds, card.start + card.duration + 30.0f);
        for (const auto& o : gOverlays)
            tlSeconds = std::max(tlSeconds, o.start + o.duration + 30.0f);
        {
            float contentEnd = 0.0f;
            for (const auto& c : clips) contentEnd = std::max(contentEnd, c.startTime + c.duration);
            for (const auto& b : bus) contentEnd = std::max(contentEnd, b.start + b.duration);
            for (const auto& s : subs) contentEnd = std::max(contentEnd, s.start + s.duration);
            for (const auto& card : titles) contentEnd = std::max(contentEnd, card.start + card.duration);
            for (const auto& o : gOverlays) contentEnd = std::max(contentEnd, o.start + o.duration);
            if (contentEnd > 0.5f) tlSeconds = std::max(tlSeconds, contentEnd * 1.20f);
        }
        float timeW = tlSeconds * pixelsPerSecond;
        ImGui::BeginChild("Timeline", ImVec2(0, tlH), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        const float meterW = 78.0f;
        tlViewW = ImGui::GetWindowWidth() - meterW;
        const float kBodyH = kClipBody;
        const float kWaveH = kClipWave;
        const float kWaveGap = kClipGap;
        float laneH = 42.0f;
        float closedH = kBodyH + 26.0f;
        float openH = kBodyH + kWaveGap + kWaveH + 26.0f;
        tlTrackH = kBodyH + 8.0f;
        ImVec2 trackPositions[17] = {};
        const float rulerH = 26.0f;
        ImVec2 rulerCursor = ImGui::GetCursorPos();
        ImGui::Dummy(ImVec2(1.0f, rulerH));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("tlbody", ImVec2(-meterW, 0), false, ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_AlwaysHorizontalScrollbar | ImGuiWindowFlags_AlwaysVerticalScrollbar);
        ImGui::PopStyleVar();
        float bodyScrollX = ImGui::GetScrollX();
        for (int zi = 0; zi < 17; zi++) {
            trackLanePos[zi] = ImVec2(0, 0);
            trackLaneH[zi] = 0;
        }
        for (int zi = 0; zi < 6; zi++) {
            gsLaneYSlot[zi] = -10000.0f;
            gsHSlot[zi] = 0;
            fxLaneYSlot[zi] = -10000.0f;
            fxLaneHSlot[zi] = 0;
        }

        busHover = false;
        ImGui::BeginChild("buslane", ImVec2(timeW + 90.0f, 58.0f), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::TextUnformatted("BUS");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click the empty lane for the whole project");
        ImGui::SameLine(46.0f);
        ImVec2 busStart = ImGui::GetCursorScreenPos();
        busOriginX = busStart.x;
        float busW = ImGui::GetContentRegionAvail().x;
        ImGui::InvisibleButton("buszone", ImVec2(std::max(8.0f, busW), 34.0f));
        bool busEmptyClick = ImGui::IsItemClicked(0) && !TimelinePointerBusy();
        if (ImGui::IsItemHovered()) {
            busHover = true;
            busHoverTime = (ImGui::GetMousePos().x - busStart.x) / pixelsPerSecond;
            if (busHoverTime < 0) busHoverTime = 0;
        }
        ImDrawList* bdl = ImGui::GetWindowDrawList();
        for (int i = 0; i < (int)bus.size(); i++) {
            float x = busStart.x + bus[i].start * pixelsPerSecond;
            float w = std::max(18.0f, bus[i].duration * pixelsPerSecond);
            ImVec2 cp0(x, busStart.y);
            ImVec2 cp1(x + w, busStart.y + 32.0f);
            bdl->AddRectFilled(cp0, cp1, IM_COL32(168, 112, 42, 235), 3.0f);
            if (i == selectedBus) bdl->AddRect(cp0, cp1, IM_COL32(255, 220, 120, 255), 3.0f, 0, 2.0f);
            char lab[64];
            snprintf(lab, sizeof(lab), "BUS %.1fs%s", bus[i].duration, BusActive(bus[i]) ? " FX" : "");
            bdl->AddText(ImVec2(cp0.x + 6, cp0.y + 4), IM_COL32(255, 245, 220, 240), lab);
            if (!ImGui::IsMouseHoveringRect(cp0, cp1) || TimelinePointerBusy()) continue;
            busEmptyClick = false;
            busHover = true;
            busHoverTime = (ImGui::GetMousePos().x - busStart.x) / pixelsPerSecond;
            ImVec2 mouse = ImGui::GetMousePos();
            if (mouse.x < cp0.x + 8 || mouse.x > cp1.x - 8) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (ImGui::IsMouseClicked(1)) {
                contextBus = i;
                selectedBus = i;
                selectedClip = -1;
                selection.clear();
                contextClip = -1;
                selectedSub = -1;
                subSelection.clear();
                mediaSel.clear();
                gOverlaySel = -1;
                openBusMenu = true;
                busGradeOpen = true;
                openedPanelThisFrame = true;
            }
            if (ImGui::IsMouseClicked(0)) {
                selectedBus = i;
                selectedClip = -1;
                selection.clear();
                contextClip = -1;
                selectedSub = -1;
                subSelection.clear();
                mediaSel.clear();
                gOverlaySel = -1;
                if (mouse.x < cp0.x + 8) { trimmingBus = i; trimBusSide = 0; }
                else if (mouse.x > cp1.x - 8) { trimmingBus = i; trimBusSide = 1; }
                else { draggingBus = i; busDragOffset = mouse.x - cp0.x; trimmingBus = -1; }
            }
        }
        if (busEmptyClick && !UnselectIfMany()) {
            float end = 0.0f;
            for (const auto& c : clips) end = std::max(end, c.startTime + c.duration);
            if (end < 0.5f) end = 5.0f;
            AddBusSegment(0.0f, end);
        }
        ImGui::EndChild();

        fxHover = -1;
        for (int fxLane = 0; fxLane <= gExtraFx; fxLane++) {
        ImGui::PushID(5000 + fxLane);
        ImGui::BeginChild("fxlane", ImVec2(timeW + 90.0f, laneH), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        if (fxLane == 0) ImGui::TextUnformatted("FX");
        else ImGui::Text("FX%d", fxLane + 1);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Effects");
        ImGui::SameLine(46.0f);
        ImVec2 fxStart = ImGui::GetCursorScreenPos();
        fxOriginSlot[fxLane] = fxStart.x;
        fxLaneYSlot[fxLane] = ImGui::GetWindowPos().y;
        fxLaneHSlot[fxLane] = ImGui::GetWindowSize().y;
        if (fxLane == 0) ovOriginX = fxStart.x;
        ImGui::InvisibleButton("fxzone", ImVec2(std::max(8.0f, ImGui::GetContentRegionAvail().x), laneH - 4));
        bool fxZoneClick = ImGui::IsItemClicked(0) && !TimelinePointerBusy();
        if (ImGui::BeginDragDropTarget()) {
            if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("FXKIND")) {
                int kind = *(const int*)payload->Data;
                float localX = ImGui::GetMousePos().x - fxStart.x;
                float st = localX / pixelsPerSecond;
                if (st < 0) st = 0;
                OverlayAdd(kind, SnapTime(-1, st));
                if (gOverlaySel >= 0 && gOverlaySel < (int)gOverlays.size()) gOverlays[gOverlaySel].lane = fxLane;
                FocusOverlay(gOverlaySel);
                fxZoneClick = false;
            }
            ImGui::EndDragDropTarget();
        }
        ImDrawList* fxl = ImGui::GetWindowDrawList();
        bool ateFx = false;
        for (int i = 0; i < (int)gOverlays.size(); i++) {
            if (gOverlays[i].lane != fxLane) continue;
            const OverlayFx& o = gOverlays[i];
            float x = fxStart.x + o.start * pixelsPerSecond;
            float w = std::max(24.0f, o.duration * pixelsPerSecond);
            ImVec2 cp0(x, fxStart.y);
            ImVec2 cp1(x + w, fxStart.y + laneH - 8);
            fxl->AddRectFilled(cp0, cp1, FxLaneColor(o.kind), 3.0f);
            if (i == gOverlaySel) fxl->AddRect(cp0, cp1, IM_COL32(255, 230, 160, 255), 3.0f, 0, 2.0f);
            fxl->AddText(ImVec2(cp0.x + 6, cp0.y + 4), IM_COL32(255, 245, 230, 240), OverlayKindName(o.kind));
            int recorded = 0;
            for (int k = 0; k < 7; k++) recorded += (int)o.anim[k].size();
            if (recorded > 0) {
                fxl->AddCircleFilled(ImVec2(cp0.x + 8.0f, cp1.y - 7.0f), 3.2f, IM_COL32(220, 48, 48, 255));
                ImGui::SetCursorScreenPos(ImVec2(cp1.x + 4.0f, cp0.y + 2.0f));
                ImGui::PushID(3000 + i);
                if (ImGui::SmallButton("Rst")) OverlayResetAnim(gOverlays[i]);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reset recorded changes");
                ImGui::PopID();
            }
            if (ImGui::IsMouseHoveringRect(cp0, cp1)) fxHover = i;
            if (!ImGui::IsMouseHoveringRect(cp0, cp1) || TimelinePointerBusy()) continue;
            ImVec2 mouse = ImGui::GetMousePos();
            if (mouse.x < cp0.x + 8 || mouse.x > cp1.x - 8) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
            if (ImGui::IsMouseClicked(1)) {
                ateFx = true;
                FocusOverlay(i);
                ovPanel = i;
                ovPanelOpen = true;
                openedPanelThisFrame = true;
            }
            if (ImGui::IsMouseClicked(0)) {
                ateFx = true;
                FocusOverlay(i);
                if (mouse.x < cp0.x + 8) { trimmingOv = i; trimOvSide = 0; draggingOv = -1; }
                else if (mouse.x > cp1.x - 8) { trimmingOv = i; trimOvSide = 1; draggingOv = -1; }
                else { draggingOv = i; ovDragOffset = mouse.x - cp0.x; trimmingOv = -1; }
            }
        }
        if (fxZoneClick && !ateFx) UnselectIfMany();
        ImGui::EndChild();
        ImGui::PopID();
        }

        for (int gsSlot = 0; gsSlot <= gExtraGs; gsSlot++) {
        ImGui::PushID(6000 + gsSlot);
        int gsTrack = (gsSlot == 0) ? kGsTrack : (kExtraGs0 + gsSlot - 1);
        float gsH = LaneHasAudioOpen(gsTrack) ? openH : closedH;
        if (gsSlot == 0) gsChildH = gsH;
        gsHSlot[gsSlot] = gsH;
        ImGui::BeginChild("gslane", ImVec2(timeW + 90.0f, gsH), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::TextUnformatted(TrackLabel(gsTrack));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Green screen");
        ImGui::SameLine(46.0f);
        ImVec2 gsStart = ImGui::GetCursorScreenPos();
        if (gsSlot == 0) {
            gsOriginX = gsStart.x;
            gsLaneY = gsStart.y - 4.0f;
        }
        gsOriginSlot[gsSlot] = gsStart.x;
        gsLaneYSlot[gsSlot] = gsStart.y - 4.0f;
        ImGui::InvisibleButton("gszone", ImVec2(ImGui::GetContentRegionAvail().x, gsH - 4));
        bool gsZoneClick = ImGui::IsItemClicked(0) && !TimelinePointerBusy();
        bool ateGs = false;
        if (ImGui::BeginDragDropTarget()) {
            const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("MEDIA");
            const ImGuiPayload* solid = payload ? nullptr : ImGui::AcceptDragDropPayload("SOLID");
            const ImGuiPayload* anim = (payload || solid) ? nullptr : ImGui::AcceptDragDropPayload("ANIM");
            int mid = -1;
            if (payload) mid = *(const int*)payload->Data;
            else if (solid) mid = EnsureSolidMedia(*(const int*)solid->Data);
            else if (anim && anim->DataSize == (int)sizeof(int)) {
                int kind = *(const int*)anim->Data;
                if (kind < 0 || kind >= kAnimCount) kind = 0;
                ImVec2 m = ImGui::GetMousePos();
                for (int i = (int)clips.size() - 1; i >= 0; --i) {
                    if (clips[i].track != gsTrack) continue;
                    float x = gsStart.x + clips[i].startTime * pixelsPerSecond;
                    float w = std::max(24.0f, clips[i].duration * pixelsPerSecond);
                    if (m.x < x || m.x > x + w || m.y < gsStart.y || m.y > gsStart.y + kBodyH) continue;
                    AnimDefaults(kind, clips[i].animDir, clips[i].animSpeed, clips[i].animOut, clips[i].animZoom, clips[i].animSpin, clips[i].animZoom0, clips[i].animIn);
                    clips[i].anim = kind;
                    SelectOnly(i);
                    animClip = i;
                    animTitle = -1;
                    animOpen = true;
                    openedPanelThisFrame = true;
                    break;
                }
            }
            if (mid >= 0 && mid < (int)media.size() && (media[mid].type == "video" || media[mid].type == "image")) {
                Clip c;
                c.mediaId = mid;
                c.duration = media[mid].duration;
                c.track = gsTrack;
                if (media[mid].type == "image") ContainGsImage(c);
                float localX = ImGui::GetMousePos().x - gsStart.x;
                AddClipOnTrack(c, localX / pixelsPerSecond);
                SelectOnly((int)clips.size() - 1);
            }
            ImGui::EndDragDropTarget();
        }
        {
            ImDrawList* gdl = ImGui::GetWindowDrawList();
            for (int i = 0; i < (int)clips.size(); i++) {
                if (clips[i].track != gsTrack) continue;
                float x = gsStart.x + clips[i].startTime * pixelsPerSecond;
                float w = std::max(24.0f, clips[i].duration * pixelsPerSecond);
                bool open = clips[i].audioOpen;
                ImVec2 cp0(x, gsStart.y);
                ImVec2 cp1(x + w, gsStart.y + kBodyH);
                ImVec2 wp0(x, cp1.y + kWaveGap);
                ImVec2 wp1(x + w, wp0.y + kWaveH);
                gdl->AddRectFilled(cp0, cp1, IM_COL32(40, 140, 70, 230), 3.0f);
                if (open) {
                    gdl->AddRectFilled(wp0, wp1, IM_COL32(16, 28, 22, 230), 2.0f);
                    DrawClipBody(gdl, wp0, wp1, clips[i]);
                    DrawVolumeLine(gdl, wp0, wp1, clips[i]);
                }
                if (i == selectedClip || IsSelected(i)) gdl->AddRect(cp0, cp1, IM_COL32(180, 255, 180, 255), 3.0f, 0, i == selectedClip ? 2.0f : 1.2f);
                DrawFadeGraph(gdl, cp0, cp1, clips[i].duration, clips[i].opIn, clips[i].opOut, IM_COL32(255, 255, 255, 235));
                std::string label = "GS";
                if (clips[i].mediaId >= 0 && clips[i].mediaId < (int)media.size())
                    label = media[clips[i].mediaId].name.substr(0, 16);
                gdl->AddText(ImVec2(cp0.x + 6, cp0.y + 4), IM_COL32(240, 255, 240, 240), label.c_str());
                DrawAudioArrow(gdl, cp0, cp1, open);
                ImVec2 hit1 = open ? wp1 : cp1;
                if (!ImGui::IsMouseHoveringRect(cp0, hit1) || TimelinePointerBusy()) continue;
                if (ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1)) ateGs = true;
                ImVec2 mouse = ImGui::GetMousePos();
                bool onArrow = AudioArrowHit(cp0, cp1, mouse);
                bool onWave = open && mouse.y >= wp0.y;
                bool atStart = mouse.x < cp0.x + 10.0f;
                bool atEnd = mouse.x > cp1.x - 10.0f;
                if (onArrow) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                else if ((onWave || (!onWave && (atStart || atEnd))) && (atStart || atEnd))
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                if (onArrow) ImGui::SetTooltip(open ? "Close audio" : "Audio");
                if (!onArrow && !onWave && (atStart || atEnd) && ImGui::IsKeyDown(ImGuiKey_LeftShift)) ImGui::SetTooltip("Opacity");
                if (onWave && (atStart || atEnd) && (ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl)))
                    ImGui::SetTooltip("Volume");
                if (open && FadeHandleRole(clips[i], wp0, wp1, w, mouse)) {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    ImGui::SetTooltip("Move volume point");
                }
                if (ImGui::IsMouseClicked(1)) {
                    if (!IsSelected(i)) SelectOnly(i);
                    else { selectedClip = i; ClearLaneRivals(); }
                    contextClip = i;
                    gsPanelClip = i;
                    gsPanelOpen = true;
                    openClipMenu = true;
                    openedPanelThisFrame = true;
                }
                if (ImGui::IsMouseClicked(0)) {
                    bool shift = ImGui::IsKeyDown(ImGuiKey_LeftShift);
                    bool ctrl = ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl);
                    if (onArrow && !shift && !ctrl) {
                        clips[i].audioOpen = !clips[i].audioOpen;
                        if (IsSelected(i)) { selectedClip = i; ClearLaneRivals(); }
                        else SelectOnly(i);
                        continue;
                    }
                    bool opacityDrag = shift && !onWave && (atStart || atEnd);
                    bool volumeDrag = ctrl && onWave && (atStart || atEnd);
                    int fadePt = open ? FadeHandleRole(clips[i], wp0, wp1, w, mouse) : 0;
                    if (fadePt && !shift) {
                        if (IsSelected(i)) { selectedClip = i; ClearLaneRivals(); }
                        else SelectOnly(i);
                        EnsureEnvelope(clips[i]);
                        int idx = EnsureFadeAnchor(clips[i], fadePt == 1 ? -1 : 1);
                        if (idx >= 0) {
                            dragVolClip = i;
                            dragVolPt = idx;
                            dragVolRole = fadePt;
                            trimmingClip = -1;
                            draggingClip = -1;
                            fadeDragClip = -1;
                        }
                        continue;
                    }
                    if (opacityDrag || volumeDrag) {
                        if (IsSelected(i)) { selectedClip = i; ClearLaneRivals(); }
                        else SelectOnly(i);
                        fadeDragClip = i;
                        fadeDragSide = atStart ? -1 : 1;
                        fadeDragKind = opacityDrag ? 1 : 2;
                        trimmingClip = -1;
                        draggingClip = -1;
                    } else if (IsSelected(i)) { selectedClip = i; ClearLaneRivals(); }
                    else SelectOnly(i);
                    if (fadeDragClip == i) {
                    } else if (!onWave && mouse.x < cp0.x + 8) { trimmingClip = i; trimSide = 0; trimAnchorX = mouse.x; trimOrigStart = clips[i].startTime; trimOrigDur = clips[i].duration; trimOrigOffset = clips[i].sourceOffset; }
                    else if (!onWave && mouse.x > cp1.x - 8) { trimmingClip = i; trimSide = 1; trimAnchorX = mouse.x; trimOrigStart = clips[i].startTime; trimOrigDur = clips[i].duration; trimOrigOffset = clips[i].sourceOffset; }
                    else { draggingClip = i; dragOffsetX = mouse.x - cp0.x; trimmingClip = -1; CaptureGroupDrag(i, -1); }
                }
            }
        }
        if (gsZoneClick && !ateGs && !marqueeLive && draggingClip < 0 && trimmingClip < 0) {
            if (!UnselectIfMany()) BeginMarquee(1, ImGui::GetMousePos());
        }
        ImGui::EndChild();
        ImGui::PopID();
        }

        ImGui::BeginChild("textlane", ImVec2(timeW + 90.0f, laneH), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::TextUnformatted("TEXT");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Titles");
        ImGui::SameLine(46.0f);
        ImVec2 textStart = ImGui::GetCursorScreenPos();
        titlesOriginX = textStart.x;
        ImGui::InvisibleButton("textzone", ImVec2(std::max(10.0f, ImGui::GetContentRegionAvail().x), laneH - 4));
        bool textZoneClick = ImGui::IsItemClicked(0) && !TimelinePointerBusy();
        bool ateTitle = false;
        if (ImGui::BeginDragDropTarget()) {
            const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("TITLE");
            const ImGuiPayload* anim = payload ? nullptr : ImGui::AcceptDragDropPayload("ANIM");
            if (payload && payload->DataSize == (int)sizeof(int)) {
                int kind = *(const int*)payload->Data;
                if (kind < 0) kind = 0;
                if (kind > kTitleKinds - 1) kind = kTitleKinds - 1;
                TitleCard card;
                card.kind = kind;
                TitleDefaults(card);
                float localX = ImGui::GetMousePos().x - textStart.x;
                card.start = SnapTime(-1, localX / pixelsPerSecond);
                if (card.start < 0) card.start = 0;
                titles.push_back(card);
                UnselectAll();
                selectedTitle = (int)titles.size() - 1;
                titleEditorOpen = true;
                titleEditId = -1;
                openedPanelThisFrame = true;
            } else if (anim && anim->DataSize == (int)sizeof(int)) {
                int kind = *(const int*)anim->Data;
                if (kind < 0 || kind >= kAnimCount) kind = 0;
                ImVec2 m = ImGui::GetMousePos();
                for (int i = (int)titles.size() - 1; i >= 0; --i) {
                    float x = textStart.x + titles[i].start * pixelsPerSecond;
                    float w = std::max(28.0f, titles[i].duration * pixelsPerSecond);
                    if (m.x < x || m.x > x + w || m.y < textStart.y || m.y > textStart.y + laneH - 8) continue;
                    AnimDefaults(kind, titles[i].animDir, titles[i].animSpeed, titles[i].animOut, titles[i].animZoom, titles[i].animSpin, titles[i].animZoom0, titles[i].animIn);
                    titles[i].anim = kind;
                    titles[i].animOpacity = 1.0f;
                    UnselectAll();
                    selectedTitle = i;
                    animTitle = i;
                    animClip = -1;
                    animOpen = true;
                    titleEditId = -1;
                    openedPanelThisFrame = true;
                    break;
                }
            }
            ImGui::EndDragDropTarget();
        }
        {
            ImDrawList* xdl = ImGui::GetWindowDrawList();
            for (int i = 0; i < (int)titles.size(); i++) {
                float x = textStart.x + titles[i].start * pixelsPerSecond;
                float w = std::max(28.0f, titles[i].duration * pixelsPerSecond);
                ImVec2 cp0(x, textStart.y);
                ImVec2 cp1(x + w, textStart.y + laneH - 8);
                xdl->AddRectFilled(cp0, cp1, IM_COL32(36, 78, 128, 235), 3.0f);
                if (i == selectedTitle)
                    xdl->AddRect(cp0, cp1, IM_COL32(210, 230, 255, 255), 3.0f, 0, 2.0f);
                std::string label = titles[i].text.empty() ? TitleKindName(titles[i].kind) : titles[i].text.substr(0, 22);
                if (HasHebrew(label)) label = ReverseUtf8(label);
                if (titles[i].anim >= 0) {
                    label += " ";
                    label += AnimName(titles[i].anim);
                }
                xdl->AddText(ImVec2(cp0.x + 6, cp0.y + 4), IM_COL32(240, 246, 255, 240), label.c_str());
                if (!ImGui::IsMouseHoveringRect(cp0, cp1) || TimelinePointerBusy()) continue;
                ateTitle = true;
                ImVec2 mouse = ImGui::GetMousePos();
                if (mouse.x < cp0.x + 8 || mouse.x > cp1.x - 8) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                if (ImGui::IsMouseClicked(1)) {
                    UnselectAll();
                    selectedTitle = i;
                    animTitle = i;
                    animClip = -1;
                    animOpen = true;
                    openedPanelThisFrame = true;
                }
                if (ImGui::IsMouseClicked(0)) {
                    UnselectAll();
                    selectedTitle = i;
                    titleEditorOpen = true;
                    openedPanelThisFrame = true;
                    if (mouse.x < cp0.x + 8) { trimmingTitle = i; trimTitleSide = 0; draggingTitle = -1; }
                    else if (mouse.x > cp1.x - 8) { trimmingTitle = i; trimTitleSide = 1; draggingTitle = -1; }
                    else { draggingTitle = i; titleDragOff = mouse.x - cp0.x; trimmingTitle = -1; }
                }
            }
        }
        if (textZoneClick && !ateTitle && !marqueeLive) UnselectIfMany();
        ImGui::EndChild();

        ImGui::BeginChild("subslane", ImVec2(timeW + 90.0f, laneH), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::TextUnformatted("SUBS");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Subtitles");
        ImGui::SameLine(46.0f);
        ImVec2 subStart = ImGui::GetCursorScreenPos();
        subsOriginX = subStart.x;
        subsLaneY = subStart.y - 4.0f;
        ImGui::InvisibleButton("subszone", ImVec2(std::max(10.0f, ImGui::GetContentRegionAvail().x), laneH - 4));
        bool subZoneClick = ImGui::IsItemClicked(0) && !TimelinePointerBusy();
        bool ateSub = false;
        bool subStyleClick = ImGui::IsItemClicked(1) && !TimelinePointerBusy();
        {
            ImDrawList* sdl = ImGui::GetWindowDrawList();
            for (int i = 0; i < (int)subs.size(); i++) {
                float x = subStart.x + subs[i].start * pixelsPerSecond;
                float w = std::max(28.0f, subs[i].duration * pixelsPerSecond);
                ImVec2 cp0(x, subStart.y);
                ImVec2 cp1(x + w, subStart.y + laneH - 8);
                sdl->AddRectFilled(cp0, cp1, IM_COL32(150, 90, 40, 230), 3.0f);
                if (i == selectedSub || std::find(subSelection.begin(), subSelection.end(), i) != subSelection.end())
                    sdl->AddRect(cp0, cp1, IM_COL32(255, 220, 160, 255), 3.0f, 0, i == selectedSub ? 2.0f : 1.2f);
                std::string label = subs[i].text.empty() ? "Text" : subs[i].text.substr(0, 22);
                if (HasHebrew(label)) label = ReverseUtf8(label);
                sdl->AddText(ImVec2(cp0.x + 6, cp0.y + 4), IM_COL32(255, 245, 230, 240), label.c_str());
                if (!ImGui::IsMouseHoveringRect(cp0, cp1) || TimelinePointerBusy()) continue;
                ateSub = true;
                ImVec2 mouse = ImGui::GetMousePos();
                if (mouse.x < cp0.x + 8 || mouse.x > cp1.x - 8) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                if (ImGui::IsMouseClicked(1)) {
                    selectedSub = i;
                    subSelection.clear();
                    subSelection.push_back(i);
                    selectedClip = -1;
                    selection.clear();
                    contextClip = -1;
                    ClearLaneRivals();
                    subStyleOpen = true;
                    openedPanelThisFrame = true;
                    subStyleClick = false;
                }
                if (ImGui::IsMouseClicked(0)) {
                    bool keep = std::find(subSelection.begin(), subSelection.end(), i) != subSelection.end();
                    ClearLaneRivals();
                    if (keep) selectedSub = i;
                    else {
                        selectedSub = i;
                        subSelection.clear();
                        subSelection.push_back(i);
                        selectedClip = -1;
                        selection.clear();
                    }
                    if (mouse.x < cp0.x + 8) { trimmingSub = i; trimSubSide = 0; }
                    else if (mouse.x > cp1.x - 8) { trimmingSub = i; trimSubSide = 1; }
                    else { draggingSub = i; subDragOffset = mouse.x - cp0.x; trimmingSub = -1; CaptureGroupDrag(-1, i); }
                    LoadSubEditor(subs[i].text);
                    editingSub = i;
                    subEditorOpen = true;
                    openedPanelThisFrame = true;
                }
            }
        }
        if (subStyleClick) { subStyleOpen = true; openedPanelThisFrame = true; }
        if (subZoneClick && !ateSub && !marqueeLive) {
            if (!UnselectIfMany()) BeginMarquee(3, ImGui::GetMousePos());
        }
        ImGui::EndChild();

        int laneList[11];
        int laneN = 0;
        for (int base = 0; base < 6; base++) laneList[laneN++] = base;
        for (int ex = 0; ex < gExtraAudio; ex++) laneList[laneN++] = kExtraAudio0 + ex;
        for (int li = 0; li < laneN; li++) {
            int t = laneList[li];
            ImGui::PushID(t);
            float thisH = (t < 3 && LaneHasAudioOpen(t)) ? openH : closedH;
            trackLaneH[t] = thisH;
            ImGui::BeginChild("track", ImVec2(timeW + 90.0f, thisH), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
            ImGui::TextUnformatted(TrackLabel(t));
            ImGui::SameLine(46.0f);
            ImVec2 trackStart = ImGui::GetCursorScreenPos();
            trackPositions[t] = trackStart;
            trackLanePos[t] = trackStart;
            float trackW = ImGui::GetContentRegionAvail().x;
            ImGui::InvisibleButton("dropzone", ImVec2(trackW, thisH - 4));

            if (ImGui::BeginDragDropTarget()) {
                const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("MEDIA");
                const ImGuiPayload* solid = payload ? nullptr : ImGui::AcceptDragDropPayload("SOLID");
                const ImGuiPayload* trans = (payload || solid || t >= 3) ? nullptr : ImGui::AcceptDragDropPayload("TRANS");
                const ImGuiPayload* anim = (payload || solid || trans || t >= 3) ? nullptr : ImGui::AcceptDragDropPayload("ANIM");
                const ImGuiPayload* fxkind = (payload || solid || trans || anim || t >= 3) ? nullptr : ImGui::AcceptDragDropPayload("FXKIND");
                const ImGuiPayload* maskpl = (payload || solid || trans || anim || fxkind || t >= 3) ? nullptr : ImGui::AcceptDragDropPayload("MASK");
                int mid = -1;
                if (payload) mid = *(const int*)payload->Data;
                else if (solid) mid = EnsureSolidMedia(*(const int*)solid->Data);
                else if (trans && trans->DataSize == (int)sizeof(int)) {
                    int fxIdx = *(const int*)trans->Data;
                    ClipEffect* fx = FxAt(fxIdx);
                    if (fx) {
                        int n = ApplyFxToSelection(fx->id(), 1.0f);
                        previewStatus = n ? std::string(fx->label()) + " on the overlap" : "Shift-click both overlapping clips";
                    }
                } else if (anim && anim->DataSize == (int)sizeof(int)) {
                    int kind = *(const int*)anim->Data;
                    if (kind < 0 || kind >= kAnimCount) kind = 0;
                    ImVec2 m = ImGui::GetMousePos();
                    for (int i = (int)clips.size() - 1; i >= 0; --i) {
                        if (clips[i].track != t) continue;
                        float x = trackStart.x + clips[i].startTime * pixelsPerSecond;
                        float w = std::max(24.0f, clips[i].duration * pixelsPerSecond);
                        if (m.x < x || m.x > x + w || m.y < trackStart.y || m.y > trackStart.y + kBodyH) continue;
                        AnimDefaults(kind, clips[i].animDir, clips[i].animSpeed, clips[i].animOut, clips[i].animZoom, clips[i].animSpin, clips[i].animZoom0, clips[i].animIn);
                        clips[i].anim = kind;
                        SelectOnly(i);
                        animClip = i;
                        animTitle = -1;
                        animOpen = true;
                        openedPanelThisFrame = true;
                        break;
                    }
                } else if (fxkind && fxkind->DataSize == (int)sizeof(int)) {
                    int kind = *(const int*)fxkind->Data;
                    ImVec2 m = ImGui::GetMousePos();
                    for (int i = (int)clips.size() - 1; i >= 0; --i) {
                        if (clips[i].track != t) continue;
                        float x = trackStart.x + clips[i].startTime * pixelsPerSecond;
                        float w = std::max(24.0f, clips[i].duration * pixelsPerSecond);
                        if (m.x < x || m.x > x + w || m.y < trackStart.y || m.y > trackStart.y + kBodyH) continue;
                        if ((int)clips[i].picFx.size() >= 8) break;
                        OverlayFx fx;
                        OverlayDefaults(fx, kind);
                        fx.duration = std::max(0.05f, clips[i].duration);
                        clips[i].picFx.push_back(fx);
                        SelectOnly(i);
                        clipFxClip = i;
                        clipFxOpen = true;
                        openedPanelThisFrame = true;
                        previewStatus = std::string(OverlayKindName(fx.kind)) + " on this clip";
                        break;
                    }
                } else if (maskpl && maskpl->DataSize == (int)sizeof(int)) {
                    int kind = *(const int*)maskpl->Data;
                    ImVec2 m = ImGui::GetMousePos();
                    for (int i = (int)clips.size() - 1; i >= 0; --i) {
                        if (clips[i].track != t) continue;
                        float x = trackStart.x + clips[i].startTime * pixelsPerSecond;
                        float w = std::max(24.0f, clips[i].duration * pixelsPerSecond);
                        if (m.x < x || m.x > x + w || m.y < trackStart.y || m.y > trackStart.y + kBodyH) continue;
                        if ((int)clips[i].masks.size() >= 4) break;
                        ClipMask mk;
                        MaskDefaults(mk, kind);
                        clips[i].masks.push_back(mk);
                        SelectOnly(i);
                        maskClip = i;
                        maskWhich = (int)clips[i].masks.size() - 1;
                        maskOpen = true;
                        openedPanelThisFrame = true;
                        previewStatus = std::string(MaskName(kind)) + " mask";
                        break;
                    }
                }
                if (mid >= 0 && mid < (int)media.size()) {
                    bool isVideo = (media[mid].type == "video" || media[mid].type == "image");
                    bool isAudio = (media[mid].type == "audio");
                    if ((t < 3 && isVideo) || (t >= 3 && isAudio)) {
                            Clip c;
                            c.mediaId = mid;
                            c.duration = media[mid].duration;
                            c.sourceOffset = 0;
                            c.track = t;
                            float localX = ImGui::GetMousePos().x - trackStart.x;
                            AddClipOnTrack(c, localX / pixelsPerSecond);
                            SelectOnly((int)clips.size() - 1);
                    }
                }
                ImGui::EndDragDropTarget();
            }

            ImDrawList* tdl = ImGui::GetWindowDrawList();
            ImVec2 trackClip0 = ImGui::GetWindowPos();
            ImVec2 trackClip1(trackClip0.x + ImGui::GetWindowSize().x, trackClip0.y + ImGui::GetWindowSize().y);
            for (int i = 0; i < (int)clips.size(); i++) {
                if (clips[i].track != t) continue;
                float x = trackStart.x + clips[i].startTime * pixelsPerSecond;
                float w = std::max(24.0f, clips[i].duration * pixelsPerSecond);
                bool audioLane = t >= 3;
                bool open = !audioLane && clips[i].audioOpen;
                ImVec2 cp0(x, trackStart.y);
                ImVec2 cp1(x + w, trackStart.y + kBodyH);
                ImVec2 wp0 = audioLane ? cp0 : ImVec2(x, cp1.y + kWaveGap);
                ImVec2 wp1 = audioLane ? cp1 : ImVec2(x + w, wp0.y + kWaveH);
                ImU32 ccol = (t < 3) ? IM_COL32(60, 120, 200, 220) : IM_COL32(70, 160, 90, 220);
                tdl->AddRectFilled(cp0, cp1, ccol, 3.0f);
                int mid = clips[i].mediaId;
                if (mid >= 0 && mid < (int)media.size() && media[mid].thumb) {
                    float tw = std::min(40.0f, w - 8.0f);
                    if (tw > 10.0f)
                        DrawThumb(tdl, cp0, ImVec2(cp0.x + tw, cp1.y), trackClip0, trackClip1, media[mid].thumb, media[mid].thumbW, media[mid].thumbH);
                }
                if (t < 3) DrawTransitionMark(tdl, cp0, cp1, i);
                if (t < 3 && !clips[i].picFx.empty()) {
                    int nfx = (int)clips[i].picFx.size();
                    float bw = (cp1.x - cp0.x) / (float)nfx;
                    float by = cp0.y + 6.0f;
                    if (by > cp1.y) by = cp1.y;
                    for (int k = 0; k < nfx; k++) {
                        float x0 = cp0.x + bw * (float)k;
                        float x1 = (k + 1 == nfx) ? cp1.x : x0 + bw;
                        tdl->AddRectFilled(ImVec2(x0, cp0.y), ImVec2(x1, by), FxLaneColor(clips[i].picFx[k].kind));
                    }
                }
                if (t < 3 && !clips[i].masks.empty()) {
                    float y0 = clips[i].picFx.empty() ? cp0.y : cp0.y + 8.0f;
                    float y1 = y0 + 5.0f;
                    if (y1 > cp1.y) y1 = cp1.y;
                    tdl->AddRectFilled(ImVec2(cp0.x, y0), ImVec2(cp1.x, y1), IM_COL32(186, 146, 214, 230));
                }
                if (audioLane) {
                    DrawClipBody(tdl, cp0, cp1, clips[i]);
                    DrawVolumeLine(tdl, cp0, cp1, clips[i]);
                } else if (open) {
                    tdl->AddRectFilled(wp0, wp1, IM_COL32(12, 18, 28, 235), 2.0f);
                    DrawClipBody(tdl, wp0, wp1, clips[i]);
                    DrawVolumeLine(tdl, wp0, wp1, clips[i]);
                }
                if (i == selectedClip || IsSelected(i)) {
                    if (i == selectedClip) EnsureEnvelope(clips[i]);
                    tdl->AddRect(cp0, cp1, IM_COL32(255, 220, 60, 255), 3.0f, 0, i == selectedClip ? 2.0f : 1.2f);
                    if (i == selectedClip) {
                        tdl->AddLine(cp0, ImVec2(cp0.x, cp1.y), IM_COL32(255, 255, 255, 255), 4.0f);
                        tdl->AddLine(ImVec2(cp1.x, cp0.y), cp1, IM_COL32(255, 255, 255, 255), 4.0f);
                        if (audioLane || open) {
                            for (int p = 0; p < (int)clips[i].volume.size(); p++) {
                                if (VolPointHidden(clips[i], clips[i].volume[p].norm)) continue;
                                float px = wp0.x + clips[i].volume[p].norm * w;
                                float py = VolPointY(wp0.y, wp1.y, clips[i].volume[p].gain);
                                tdl->AddCircleFilled(ImVec2(px, py), 4.5f, IM_COL32(255, 255, 255, 255));
                            }
                        }
                    }
                }
                if (!audioLane) DrawFadeGraph(tdl, cp0, cp1, clips[i].duration, clips[i].opIn, clips[i].opOut, IM_COL32(255, 255, 255, 235));
                if (t < 3) DrawAudioArrow(tdl, cp0, cp1, clips[i].audioOpen);
                std::string label = media[clips[i].mediaId].name.substr(0, 14);
                char extra[48];
                snprintf(extra, sizeof(extra), " %.1fs", clips[i].duration);
                label += extra;
                if (clips[i].ramp) label += " RAMP";
                else if (std::fabs(clips[i].speed - 1.0f) > 0.02f) {
                    char sp[16];
                    snprintf(sp, sizeof(sp), " x%.2g", clips[i].speed);
                    label += sp;
                }
                if (clips[i].reverse) label += " REV";
                if (clips[i].fadeIn) label += " FI";
                if (clips[i].fadeOut) label += " FO";
                if (clips[i].anim >= 0) {
                    label += " ";
                    label += AnimName(clips[i].anim);
                }
                if (!clips[i].fxOut.empty()) {
                    ClipEffect* fx = FxFind(clips[i].fxOut.c_str());
                    if (fx) {
                        label += " ";
                        label += fx->badge();
                    }
                }
                tdl->AddText(ImVec2(cp0.x + 44, cp0.y + 4), IM_COL32(255, 255, 255, 230), label.c_str());

                ImVec2 hover1 = (!audioLane && open) ? wp1 : cp1;
                if (ImGui::IsMouseHoveringRect(cp0, hover1)) {
                    float mx = ImGui::GetMousePos().x;
                    float my = ImGui::GetMousePos().y;
                    bool edge = mx < cp0.x + 10.0f || mx > cp1.x - 10.0f;
                    bool onArrow = t < 3 && AudioArrowHit(cp0, cp1, ImGui::GetMousePos());
                    if (onArrow) {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        ImGui::SetTooltip(open ? "Close audio" : "Audio");
                    } else if (t < 3) {
                        ImVec2 fa, fb;
                        int owner = -1;
                        if (TransitionMarkBox(i, cp0, cp1, fa, fb, owner) && ImGui::IsMouseHoveringRect(fa, fb)) {
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                            ImGui::SetTooltip("Transition — Delete removes it");
                        } else if (edge) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                        if (!clips[i].picFx.empty() && my >= cp0.y && my < cp0.y + 8.0f && !edge) {
                            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                            std::string tip;
                            for (const OverlayFx& fx : clips[i].picFx) {
                                if (!tip.empty()) tip += ", ";
                                tip += OverlayKindName(fx.kind);
                            }
                            ImGui::SetTooltip("%s", tip.c_str());
                        }
                        if (!clips[i].masks.empty() && !edge) {
                            float y0 = clips[i].picFx.empty() ? cp0.y : cp0.y + 8.0f;
                            if (my >= y0 && my < y0 + 6.0f) {
                                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                                ImGui::SetTooltip("Mask");
                            }
                        }
                    } else if (edge) ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    if (!audioLane && !onArrow && edge && my < wp0.y && ImGui::IsKeyDown(ImGuiKey_LeftShift)) ImGui::SetTooltip("Opacity");
                    bool volEdge = edge && (audioLane || (open && my >= wp0.y));
                    if (volEdge && (ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl)))
                        ImGui::SetTooltip("Volume");
                    if ((audioLane || open) && FadeHandleRole(clips[i], wp0, wp1, w, ImGui::GetMousePos())) {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        ImGui::SetTooltip("Move volume point");
                    }
                }
            }

            bool ateClip = false;
            if (draggingClip < 0 && trimmingClip < 0 && dragVolClip < 0 && fadeDragClip < 0) {
                for (int i = (int)clips.size() - 1; i >= 0; --i) {
                    if (clips[i].track != t) continue;
                    float x = trackStart.x + clips[i].startTime * pixelsPerSecond;
                    float w = std::max(24.0f, clips[i].duration * pixelsPerSecond);
                    bool audioLane = t >= 3;
                    bool open = !audioLane && clips[i].audioOpen;
                    ImVec2 cp0(x, trackStart.y);
                    ImVec2 cp1(x + w, trackStart.y + kBodyH);
                    ImVec2 wp0 = audioLane ? cp0 : ImVec2(x, cp1.y + kWaveGap);
                    ImVec2 wp1 = audioLane ? cp1 : ImVec2(x + w, wp0.y + kWaveH);
                    ImVec2 hit1 = (!audioLane && open) ? wp1 : cp1;
                    if (!ImGui::IsMouseHoveringRect(cp0, hit1) || TimelinePointerBusy()) continue;
                    if (ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1) || ImGui::IsMouseDoubleClicked(0)) ateClip = true;
                    ImVec2 mouse = ImGui::GetMousePos();
                    if (t < 3) {
                        ImVec2 fa, fb;
                        int owner = -1;
                        if (TransitionMarkBox(i, cp0, cp1, fa, fb, owner) && ImGui::IsMouseHoveringRect(fa, fb)) {
                            if (ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1)) {
                                ClearLaneRivals();
                                selection.clear();
                                selectedClip = -1;
                                contextClip = -1;
                                selectedSub = -1;
                                subSelection.clear();
                                selectedFx = owner;
                                previewStatus = "Transition — Delete removes it";
                                break;
                            }
                        }
                        if (!clips[i].picFx.empty() && mouse.y >= cp0.y && mouse.y < cp0.y + 8.0f
                            && (ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1))) {
                            SelectOnly(i);
                            clipFxClip = i;
                            clipFxOpen = true;
                            openedPanelThisFrame = true;
                            break;
                        }
                        if (!clips[i].masks.empty()) {
                            float y0 = clips[i].picFx.empty() ? cp0.y : cp0.y + 8.0f;
                            if (mouse.y >= y0 && mouse.y < y0 + 6.0f && (ImGui::IsMouseClicked(0) || ImGui::IsMouseClicked(1))) {
                                SelectOnly(i);
                                maskClip = i;
                                maskWhich = 0;
                                maskOpen = true;
                                openedPanelThisFrame = true;
                                break;
                            }
                        }
                    }
                    bool onArrow = t < 3 && AudioArrowHit(cp0, cp1, mouse);
                    bool onStrip = !audioLane && open && mouse.y >= wp0.y;
                    bool volHere = audioLane || onStrip;
                    bool atStart = mouse.x < cp0.x + 10.0f;
                    bool atEnd = mouse.x > cp1.x - 10.0f;
                    if (ImGui::IsMouseClicked(0)) {
                        bool shift = ImGui::IsKeyDown(ImGuiKey_LeftShift);
                        bool ctrl = ImGui::IsKeyDown(ImGuiKey_LeftCtrl) || ImGui::IsKeyDown(ImGuiKey_RightCtrl);
                        if (onArrow && !shift && !ctrl) {
                            clips[i].audioOpen = !clips[i].audioOpen;
                            if (IsSelected(i)) { selectedClip = i; ClearLaneRivals(); }
                            else SelectOnly(i);
                            break;
                        }
                        bool opacityDrag = !audioLane && shift && !onStrip && (atStart || atEnd);
                        bool volumeDrag = ctrl && volHere && (atStart || atEnd);
                        int fadePt = volHere ? FadeHandleRole(clips[i], wp0, wp1, w, mouse) : 0;
                        if (fadePt && !shift) {
                            if (IsSelected(i)) { selectedClip = i; ClearLaneRivals(); }
                            else SelectOnly(i);
                            EnsureEnvelope(clips[i]);
                            int idx = EnsureFadeAnchor(clips[i], fadePt == 1 ? -1 : 1);
                            if (idx >= 0) {
                                dragVolClip = i;
                                dragVolPt = idx;
                                dragVolRole = fadePt;
                                trimmingClip = -1;
                                draggingClip = -1;
                                fadeDragClip = -1;
                            }
                            break;
                        }
                        if (opacityDrag || volumeDrag) {
                            if (IsSelected(i)) { selectedClip = i; ClearLaneRivals(); }
                            else SelectOnly(i);
                            fadeDragClip = i;
                            fadeDragSide = atStart ? -1 : 1;
                            fadeDragKind = opacityDrag ? 1 : 2;
                            trimmingClip = -1;
                            draggingClip = -1;
                            break;
                        }
                    }
                    if (ImGui::IsMouseClicked(0) && std::fabs(mouse.x - (trackStart.x + currentTime * pixelsPerSecond)) <= 6.0f) {
                        draggingPlayhead = true;
                        shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
                        ResetAudioSync();
                        if (player) player->lastPts = -1;
#endif
                        break;
                    }
                    if (ImGui::IsMouseClicked(1)) {
                        if (!IsSelected(i)) SelectOnly(i);
                        else { selectedClip = i; ClearLaneRivals(); }
                        contextClip = i;
                        EnsureEnvelope(clips[i]);
                        openClipMenu = true;
                        break;
                    }
                    if (ImGui::IsMouseDoubleClicked(0) && volHere) {
                        if (FadeHandleRole(clips[i], wp0, wp1, w, mouse)) break;
                        SelectOnly(i);
                        EnsureEnvelope(clips[i]);
                        float n = (mouse.x - wp0.x) / w;
                        float g = (wp1.y - mouse.y) / std::max(1.0f, wp1.y - wp0.y);
                        if (n < 0) n = 0;
                        if (n > 1) n = 1;
                        if (g < 0) g = 0;
                        if (g > 1) g = 1;
                        if (!VolPointHidden(clips[i], n)) {
                            auto& pts = clips[i].volume;
                            size_t at = 0;
                            while (at < pts.size() && pts[at].norm < n) at++;
                            pts.insert(pts.begin() + at, {n, g});
                        }
                        break;
                    }
                    if (!ImGui::IsMouseClicked(0)) continue;
                    if (ImGui::GetIO().KeyShift && !onStrip && !audioLane) {
                        ToggleSelect(i);
                        break;
                    }
                    if (IsSelected(i)) { selectedClip = i; ClearLaneRivals(); }
                    else SelectOnly(i);
                    EnsureEnvelope(clips[i]);
                    int hit = -1;
                    if (volHere) {
                        for (int p = 0; p < (int)clips[i].volume.size(); p++) {
                            if (VolPointHidden(clips[i], clips[i].volume[p].norm)) continue;
                            float px = wp0.x + clips[i].volume[p].norm * w;
                            float py = VolPointY(wp0.y, wp1.y, clips[i].volume[p].gain);
                            float dx = mouse.x - px, dy = mouse.y - py;
                            if (dx * dx + dy * dy <= 64.0f) { hit = p; break; }
                        }
                    }
                    if (hit >= 0) {
                        dragVolClip = i;
                        dragVolPt = hit;
                        float dur = clips[i].duration;
                        float local = clips[i].volume[hit].norm * dur;
                        if (clips[i].volIn > 0.02f && std::fabs(local - clips[i].volIn) <= 0.06f) dragVolRole = 1;
                        else if (clips[i].volOut > 0.02f && std::fabs((dur - local) - clips[i].volOut) <= 0.06f) dragVolRole = 2;
                        else dragVolRole = 0;
                    } else if (!onStrip) {
                        float mx = mouse.x;
                        bool edge = (mx < cp0.x + 8.0f) || (mx > cp1.x - 8.0f);
                        if (edge || activeTool == 1) {
                            trimmingClip = i;
                            trimSide = (mx < cp0.x + 8.0f) ? -1 : 1;
                            if (mx > cp1.x - 8.0f) trimSide = 1;
                            trimAnchorX = mx;
                            trimOrigStart = clips[i].startTime;
                            trimOrigDur = clips[i].duration;
                            trimOrigOffset = clips[i].sourceOffset;
                        } else {
                            draggingClip = i;
                            dragOffsetX = mx - cp0.x;
                            CaptureGroupDrag(i, -1);
                        }
                    } else {
                        draggingClip = i;
                        dragOffsetX = mouse.x - cp0.x;
                        CaptureGroupDrag(i, -1);
                    }
                    break;
                }
            }
            if (!ateClip && ImGui::IsItemClicked(0) && !TimelinePointerBusy()
                && draggingClip < 0 && trimmingClip < 0 && dragVolClip < 0 && fadeDragClip < 0 && !marqueeLive) {
                ImVec2 mouse = ImGui::GetMousePos();
                float phx = trackStart.x + currentTime * pixelsPerSecond;
                if (std::fabs(mouse.x - phx) <= 6.0f) {
                    draggingPlayhead = true;
                    shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
                    ResetAudioSync();
                    if (player) player->lastPts = -1;
#endif
                } else if (!UnselectIfMany()) {
                    BeginMarquee(t < 3 ? 1 : 2, mouse);
                }
            }
            ImGui::EndChild();
            ImGui::PopID();
        }

        if (TimelinePointerBusy()) ClearTimelineDrags();

        if (marqueeLive) {
            if (ImGui::IsMouseDown(0)) {
                ImVec2 m = ImGui::GetMousePos();
                float dx = m.x - marqueeStart.x;
                float dy = m.y - marqueeStart.y;
                if (dx * dx + dy * dy > 16.0f) marqueeMoved = true;
                if (marqueeMoved) {
                    ApplyMarquee(m);
                    ImDrawList* fg = ImGui::GetForegroundDrawList();
                    ImVec2 a(std::min(marqueeStart.x, m.x), std::min(marqueeStart.y, m.y));
                    ImVec2 b(std::max(marqueeStart.x, m.x), std::max(marqueeStart.y, m.y));
                    fg->AddRectFilled(a, b, IM_COL32(90, 160, 255, 45));
                    fg->AddRect(a, b, IM_COL32(190, 220, 255, 230), 0.0f, 0, 1.5f);
                }
            } else {
                if (marqueeKind == 3 && !marqueeMoved) {
                    Subtitle s;
                    float st = (marqueeStart.x - subsOriginX) / pixelsPerSecond;
                    if (st < 0) st = 0;
                    s.start = SnapTime(-1, st);
                    s.duration = 3.0f;
                    subs.push_back(s);
                    selectedSub = (int)subs.size() - 1;
                    subSelection.clear();
                    subSelection.push_back(selectedSub);
                    selectedClip = -1;
                    selection.clear();
                    selectedBus = -1;
                    editingSub = selectedSub;
                    LoadSubEditor("");
                    subEditorOpen = true;
                    openedPanelThisFrame = true;
                }
                marqueeLive = false;
                marqueeKind = 0;
                marqueeMoved = false;
            }
        }

        if (dragVolClip >= 0 && dragVolClip < (int)clips.size()) {
            int tr = clips[dragVolClip].track;
            bool gsLane = IsGsTrack(tr);
            bool audioBox = IsAudioTrack(tr);
            bool avLane = gsLane || audioBox || IsVideoTrack(tr);
            if (ImGui::IsMouseDown(0) && dragVolPt >= 0 && dragVolPt < (int)clips[dragVolClip].volume.size() && avLane) {
                ImVec2 mouse = ImGui::GetMousePos();
                int slot = GsSlotOf(tr);
                float baseY = gsLane ? ((slot >= 0 ? gsLaneYSlot[slot] : gsLaneY) + 4.0f) : trackPositions[tr].y;
                float top = audioBox ? baseY : (baseY + kBodyH + kWaveGap);
                float bot = audioBox ? top + kBodyH : top + kWaveH;
                float xOrigin = gsLane ? (slot >= 0 ? gsOriginSlot[slot] : gsOriginX) : trackPositions[tr].x;
                float x0 = xOrigin + clips[dragVolClip].startTime * pixelsPerSecond;
                float w = std::max(24.0f, clips[dragVolClip].duration * pixelsPerSecond);
                float n = (mouse.x - x0) / w;
                float g = (bot - mouse.y) / std::max(1.0f, bot - top);
                if (n < 0) n = 0;
                if (n > 1) n = 1;
                if (g < 0) g = 0;
                if (g > 1) g = 1;
                Clip& c = clips[dragVolClip];
                auto& pts = c.volume;
                if (dragVolRole == 1 || dragVolRole == 2) {
                    float dur = c.duration;
                    float other = dragVolRole == 1 ? c.volOut : c.volIn;
                    float cap = dur - std::max(0.0f, other) - 0.05f;
                    if (cap < 0.05f) cap = dur * 0.45f;
                    float len = dragVolRole == 1 ? n * dur : (1.0f - n) * dur;
                    if (len < 0.03f) len = 0.0f;
                    if (len > cap) len = cap;
                    if (len <= 0.02f) {
                        if (dragVolPt > 0 && dragVolPt < (int)pts.size() - 1)
                            pts.erase(pts.begin() + dragVolPt);
                        if (dragVolRole == 1) c.volIn = 0.0f;
                        else c.volOut = 0.0f;
                        dragVolPt = -1;
                        dragVolRole = 0;
                        dragVolClip = -1;
                    } else if (dragVolPt > 0 && dragVolPt < (int)pts.size() - 1) {
                        float nn = dragVolRole == 1 ? len / dur : 1.0f - len / dur;
                        float lo = pts[dragVolPt - 1].norm + 0.01f;
                        float hi = pts[dragVolPt + 1].norm - 0.01f;
                        if (nn < lo) nn = lo;
                        if (nn > hi) nn = hi;
                        pts[dragVolPt].norm = nn;
                        pts[dragVolPt].gain = g;
                        if (dragVolRole == 1) c.volIn = nn * dur;
                        else c.volOut = (1.0f - nn) * dur;
                    }
                } else {
                    if (dragVolPt == 0) n = 0;
                    if (dragVolPt == (int)pts.size() - 1) n = 1;
                    if (dragVolPt > 0 && dragVolPt < (int)pts.size() - 1) {
                        float lo = pts[dragVolPt - 1].norm + 0.01f;
                        float hi = pts[dragVolPt + 1].norm - 0.01f;
                        if (n < lo) n = lo;
                        if (n > hi) n = hi;
                    }
                    pts[dragVolPt].norm = n;
                    pts[dragVolPt].gain = g;
                }
                ImGui::SetTooltip("%d", (int)std::lround(g * 128.0f));
                shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
                ResetAudioSync();
#endif
            } else {
                dragVolClip = -1;
                dragVolPt = -1;
                dragVolRole = 0;
            }
        }

        if (trimmingClip >= 0 && trimmingClip < (int)clips.size()) {
            if (ImGui::IsMouseDown(0)) {
                ApplyTrim(trimmingClip, ImGui::GetMousePos().x);
                shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
                ResetAudioSync();
#endif
            } else trimmingClip = -1;
        }

        if (fadeDragClip >= 0 && fadeDragClip < (int)clips.size()) {
            if (ImGui::IsMouseDown(0)) {
                Clip& c = clips[fadeDragClip];
                int tr = c.track;
                int slot = GsSlotOf(tr);
                float origin = timeOriginX;
                if (slot >= 0) origin = gsOriginSlot[slot];
                else if ((IsVideoTrack(tr) || IsAudioTrack(tr)) && tr < 17) origin = trackPositions[tr].x;
                float x0 = origin + c.startTime * pixelsPerSecond;
                float span = std::max(24.0f, c.duration * pixelsPerSecond);
                float mx = ImGui::GetMousePos().x;
                float len = (fadeDragSide < 0) ? (mx - x0) / pixelsPerSecond : (x0 + span - mx) / pixelsPerSecond;
                if (len < 0.03f) len = 0.0f;
                float cap = c.duration - 0.05f;
                if (cap < 0.0f) cap = 0.0f;
                if (len > cap) len = cap;
                if (fadeDragKind == 2) {
                    float oldLen = fadeDragSide < 0 ? c.volIn : c.volOut;
                    if (fadeDragSide < 0) c.volIn = len;
                    else c.volOut = len;
                    MoveFadeAnchor(c, fadeDragSide, oldLen);
#ifdef HAVE_FFMPEG
                    ResetAudioSync();
#endif
                } else {
                    if (fadeDragSide < 0) c.opIn = len;
                    else c.opOut = len;
                }
                shownLocal = -1000.0f;
            } else fadeDragClip = -1;
        }

        if (draggingClip >= 0 && draggingClip < (int)clips.size() && trimmingClip < 0 && fadeDragClip < 0) {
            if (ImGui::IsMouseDown(0)) {
                ImVec2 mouse = ImGui::GetMousePos();
                int tr = clips[draggingClip].track;
                int slotNow = GsSlotOf(tr);
                float origin = (slotNow >= 0) ? gsOriginSlot[slotNow] : ((tr >= 0 && tr < 17) ? trackPositions[tr].x : timeOriginX);
                float newStart = (mouse.x - dragOffsetX - origin) / pixelsPerSecond;
                newStart = SnapStart(draggingClip, clips[draggingClip].duration, newStart);
                if (groupClipDrag.empty() && groupSubDrag.empty()) clips[draggingClip].startTime = newStart;
                else ApplyGroupDelta(newStart - groupAnchor);
                int mid = clips[draggingClip].mediaId;
                bool isVideo = mid >= 0 && mid < (int)media.size() && (media[mid].type == "video" || media[mid].type == "image");
                bool isAudio = mid >= 0 && mid < (int)media.size() && media[mid].type == "audio";
                int prevTrack = clips[draggingClip].track;
                int landed = -1;
                if (isVideo) {
                    for (int s = 0; s <= gExtraGs; s++) {
                        if (gsHSlot[s] > 1.0f && mouse.y >= gsLaneYSlot[s] && mouse.y < gsLaneYSlot[s] + gsHSlot[s]) {
                            landed = (s == 0) ? kGsTrack : (kExtraGs0 + s - 1);
                            break;
                        }
                    }
                }
                if (landed < 0) {
                    int order[11];
                    int nOrder = 0;
                    for (int t = 0; t < 6; t++) order[nOrder++] = t;
                    for (int ex = 0; ex < gExtraAudio; ex++) order[nOrder++] = kExtraAudio0 + ex;
                    for (int oi = 0; oi < nOrder; oi++) {
                        int t = order[oi];
                        float ty = trackPositions[t].y;
                        if (trackLaneH[t] > 1.0f && mouse.y >= ty && mouse.y < ty + trackLaneH[t]) {
                            if ((t < 3 && isVideo) || (IsAudioTrack(t) && isAudio)) landed = t;
                            break;
                        }
                    }
                }
                if (landed >= 0) clips[draggingClip].track = landed;
                if (clips[draggingClip].track != prevTrack) {
                    bool nowGs = IsGsTrack(clips[draggingClip].track);
                    bool wasGs = IsGsTrack(prevTrack);
                    if (nowGs && !wasGs) {
                        if (clips[draggingClip].gsFit != 2 && GsScaleIdentity(clips[draggingClip]))
                            ContainGsImage(clips[draggingClip]);
                    } else if (wasGs && !nowGs) {
                        ReleaseGsImageContain(clips[draggingClip]);
                    }
                    FollowLeaderChannel(draggingClip, prevTrack);
                }
                float joined = ButtToNeighbor(clips[draggingClip].track, draggingClip, clips[draggingClip].duration, clips[draggingClip].startTime);
                float extra = joined - clips[draggingClip].startTime;
                if (std::fabs(extra) > 0.0004f) {
                    if (groupClipDrag.empty() && groupSubDrag.empty()) clips[draggingClip].startTime = joined;
                    else ApplyGroupDelta(joined - groupAnchor);
                }
            } else { draggingClip = -1; ClearGroupDrag(); }
        }

        if (trimmingBus >= 0 && trimmingBus < (int)bus.size()) {
            if (ImGui::IsMouseDown(0)) {
                float mx = (ImGui::GetMousePos().x - busOriginX) / pixelsPerSecond;
                BusSegment& s = bus[trimmingBus];
                if (trimBusSide == 1) {
                    float end = SnapTime(-1, mx);
                    float nd = end - s.start;
                    if (nd < 0.2f) nd = 0.2f;
                    s.duration = nd;
                } else {
                    float end = s.start + s.duration;
                    float ns = SnapTime(-1, mx);
                    if (ns < 0) ns = 0;
                    if (ns > end - 0.2f) ns = end - 0.2f;
                    s.duration = end - ns;
                    s.start = ns;
                }
            } else trimmingBus = -1;
        }

        if (draggingBus >= 0 && draggingBus < (int)bus.size() && trimmingBus < 0) {
            if (ImGui::IsMouseDown(0)) {
                float ns = (ImGui::GetMousePos().x - busDragOffset - busOriginX) / pixelsPerSecond;
                bus[draggingBus].start = SnapTime(-1, ns);
            } else draggingBus = -1;
        }

        if (trimmingOv >= 0 && trimmingOv < (int)gOverlays.size()) {
            if (ImGui::IsMouseDown(0)) {
                int lane = gOverlays[trimmingOv].lane;
                if (lane < 0 || lane > gExtraFx) lane = 0;
                float origin = (fxLaneHSlot[lane] > 1.0f) ? fxOriginSlot[lane] : ovOriginX;
                float mx = (ImGui::GetMousePos().x - origin) / pixelsPerSecond;
                OverlayFx& o = gOverlays[trimmingOv];
                if (trimOvSide == 1) {
                    float nd = SnapTime(-1, mx) - o.start;
                    if (nd < 0.2f) nd = 0.2f;
                    o.duration = nd;
                } else {
                    float end = o.start + o.duration;
                    float ns = SnapTime(-1, mx);
                    if (ns < 0) ns = 0;
                    if (ns > end - 0.2f) ns = end - 0.2f;
                    o.duration = end - ns;
                    o.start = ns;
                }
            } else trimmingOv = -1;
        }
        if (draggingOv >= 0 && draggingOv < (int)gOverlays.size() && trimmingOv < 0) {
            if (ImGui::IsMouseDown(0)) {
                ImVec2 mouse = ImGui::GetMousePos();
                int lane = gOverlays[draggingOv].lane;
                if (lane < 0 || lane > gExtraFx) lane = 0;
                for (int L = 0; L <= gExtraFx; L++) {
                    if (fxLaneHSlot[L] > 1.0f && mouse.y >= fxLaneYSlot[L] && mouse.y < fxLaneYSlot[L] + fxLaneHSlot[L]) {
                        lane = L;
                        break;
                    }
                }
                gOverlays[draggingOv].lane = lane;
                float origin = (fxLaneHSlot[lane] > 1.0f) ? fxOriginSlot[lane] : ovOriginX;
                float ns = (mouse.x - ovDragOffset - origin) / pixelsPerSecond;
                if (ns < 0) ns = 0;
                gOverlays[draggingOv].start = SnapTime(-1, ns);
            } else draggingOv = -1;
        }

        if (trimmingSub >= 0 && trimmingSub < (int)subs.size()) {
            if (ImGui::IsMouseDown(0) && !TimelinePointerBusy()) {
                float mx = (ImGui::GetMousePos().x - subsOriginX) / pixelsPerSecond;
                Subtitle& s = subs[trimmingSub];
                if (trimSubSide == 1) {
                    float nd = SnapTime(-1, mx) - s.start;
                    if (nd < 0.3f) nd = 0.3f;
                    s.duration = nd;
                } else {
                    float end = s.start + s.duration;
                    float ns = SnapTime(-1, mx);
                    if (ns < 0) ns = 0;
                    if (ns > end - 0.3f) ns = end - 0.3f;
                    s.duration = end - ns;
                    s.start = ns;
                }
            } else trimmingSub = -1;
        }
        if (draggingSub >= 0 && draggingSub < (int)subs.size() && trimmingSub < 0) {
            if (ImGui::IsMouseDown(0) && !TimelinePointerBusy()) {
                float ns = (ImGui::GetMousePos().x - subDragOffset - subsOriginX) / pixelsPerSecond;
                ns = SnapTime(-1, ns);
                if (groupClipDrag.empty() && groupSubDrag.empty()) subs[draggingSub].start = ns;
                else ApplyGroupDelta(ns - groupAnchor);
            } else { draggingSub = -1; ClearGroupDrag(); }
        }
        if (trimmingTitle >= 0 && trimmingTitle < (int)titles.size()) {
            if (ImGui::IsMouseDown(0) && !TimelinePointerBusy()) {
                float mx = (ImGui::GetMousePos().x - titlesOriginX) / pixelsPerSecond;
                TitleCard& card = titles[trimmingTitle];
                if (trimTitleSide == 1) {
                    float nd = SnapTime(-1, mx) - card.start;
                    if (nd < 0.3f) nd = 0.3f;
                    card.duration = nd;
                } else {
                    float end = card.start + card.duration;
                    float ns = SnapTime(-1, mx);
                    if (ns < 0) ns = 0;
                    if (ns > end - 0.3f) ns = end - 0.3f;
                    card.duration = end - ns;
                    card.start = ns;
                }
            } else trimmingTitle = -1;
        }
        if (draggingTitle >= 0 && draggingTitle < (int)titles.size() && trimmingTitle < 0) {
            if (ImGui::IsMouseDown(0) && !TimelinePointerBusy()) {
                float ns = (ImGui::GetMousePos().x - titleDragOff - titlesOriginX) / pixelsPerSecond;
                ns = SnapTime(-1, ns);
                if (ns < 0) ns = 0;
                titles[draggingTitle].start = ns;
            } else draggingTitle = -1;
        }

        float phX = trackPositions[0].x + currentTime * pixelsPerSecond;
        ImVec2 tlMin = ImGui::GetWindowPos();
        float tlBottom = tlMin.y + ImGui::GetWindowSize().y;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(phX, tlMin.y), ImVec2(phX, tlBottom), IM_COL32(255, 50, 50, 255), 2.0f);

        if (draggingPlayhead && !previewScrub) {
            if (ImGui::IsMouseDown(0)) {
                float newTime = (ImGui::GetMousePos().x - trackPositions[0].x) / pixelsPerSecond;
                if (newTime < 0) newTime = 0;
                if (std::fabs(newTime - currentTime) > 0.0001f) {
                    currentTime = newTime;
                    shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
                    ResetAudioSync();
                    if (player) player->lastPts = -1;
#endif
                }
            } else draggingPlayhead = false;
        }

        if (isPlaying || draggingClip >= 0 || draggingPlayhead || trimmingClip >= 0 || fadeDragClip >= 0) {
            float mx = ImGui::GetMousePos().x;
            float viewL = tlMin.x;
            float viewR = tlMin.x + ImGui::GetWindowSize().x;
            if (draggingClip >= 0 || draggingPlayhead || trimmingClip >= 0 || fadeDragClip >= 0) {
                if (mx > viewR - 28.0f) ImGui::SetScrollX(ImGui::GetScrollX() + 30.0f);
                else if (mx < viewL + 16.0f) ImGui::SetScrollX(std::max(0.0f, ImGui::GetScrollX() - 30.0f));
            }
            if (isPlaying && !draggingPlayhead) {
                float phContent = ImGui::GetScrollX() + (phX - tlMin.x);
                float viewRight = ImGui::GetScrollX() + ImGui::GetWindowSize().x - 80.0f;
                if (phContent > viewRight)
                    ImGui::SetScrollX(std::max(0.0f, phContent - ImGui::GetWindowSize().x * 0.35f));
            }
        }

        ImGui::Dummy(ImVec2(timeW + 90.0f, 1.0f));
        ImGui::EndChild();

        ImGui::SetCursorPos(rulerCursor);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowScroll(ImVec2(bodyScrollX, 0.0f));
        ImGui::BeginChild("ruler", ImVec2(-meterW, rulerH), true, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        ImGui::PopStyleVar();
        float gutter = 46.0f;
        ImGui::SetCursorPos(ImVec2(gutter, 4.0f));
        float rulerOrigin = ImGui::GetCursorScreenPos().x;
        ImGui::InvisibleButton("rulerhit", ImVec2(std::max(10.0f, timeW), 16.0f));
        {
            ImDrawList* rdl = ImGui::GetWindowDrawList();
            ImVec2 rr0 = ImGui::GetItemRectMin();
            ImVec2 rr1 = ImGui::GetItemRectMax();
            for (int s = 0; s <= (int)tlSeconds; s++) {
                float x = rulerOrigin + s * pixelsPerSecond;
                bool major = (s % 5) == 0;
                rdl->AddLine(ImVec2(x, rr0.y + (major ? 0.0f : 8.0f)), ImVec2(x, rr1.y), IM_COL32(180, 180, 180, major ? 230 : 110));
                if (major) {
                    char lab[16];
                    snprintf(lab, sizeof(lab), "%d:%02d", s / 60, s % 60);
                    rdl->AddText(ImVec2(x + 2.0f, rr0.y - 2.0f), IM_COL32(210, 210, 210, 255), lab);
                }
            }
            if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(0)) {
                float nt = (ImGui::GetMousePos().x - rulerOrigin) / pixelsPerSecond;
                if (nt < 0) nt = 0;
                currentTime = nt;
                shownLocal = -1000.0f;
                draggingPlayhead = true;
#ifdef HAVE_FFMPEG
                ResetAudioSync();
                if (player) player->lastPts = -1;
#endif
            }
            ImVec2 wp = ImGui::GetWindowPos();
            float ph = rulerOrigin + currentTime * pixelsPerSecond;
            rdl->AddLine(ImVec2(ph, wp.y), ImVec2(ph, wp.y + ImGui::GetWindowSize().y), IM_COL32(255, 50, 50, 255), 2.0f);
        }
        ImGui::SetCursorPos(ImVec2(timeW + 90.0f + ImGui::GetStyle().ScrollbarSize, 0.0f));
        ImGui::Dummy(ImVec2(1.0f, 1.0f));
        ImGui::EndChild();
        {
            static float showL = 0.0f, showR = 0.0f, hold = 0.0f;
            float fall = std::exp(-std::max(0.0f, io.DeltaTime) * 8.0f);
            float holdFall = std::exp(-std::max(0.0f, io.DeltaTime) * 1.4f);
            if (masterRawL > showL) showL = masterRawL; else showL *= fall;
            if (masterRawR > showR) showR = masterRawR; else showR *= fall;
            float loud = showL > showR ? showL : showR;
            if (loud >= hold) hold = loud; else hold *= holdFall;
            masterRawL = 0.0f;
            masterRawR = 0.0f;
            ImVec2 host = ImGui::GetWindowPos();
            ImVec2 hostSz = ImGui::GetWindowSize();
            float pad = ImGui::GetStyle().WindowPadding.x;
            ImGui::SetCursorScreenPos(ImVec2(host.x + hostSz.x - meterW - pad * 0.5f, host.y + rulerH + 2.0f));
            float colH = hostSz.y - rulerH - 10.0f;
            if (colH < 48.0f) colH = 48.0f;
            ImGui::BeginChild("masterout", ImVec2(meterW - 4.0f, colH), false, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoBackground);
            float meterH = colH * 0.46f;
            if (meterH < 36.0f) meterH = 36.0f;
            if (meterH > colH - 48.0f) meterH = colH - 48.0f;
            ImVec2 m0 = ImGui::GetCursorScreenPos();
            float mW = ImGui::GetContentRegionAvail().x;
            ImGui::InvisibleButton("meterhit", ImVec2(mW, meterH));
            ImDrawList* mdl = ImGui::GetWindowDrawList();
            ImVec2 m1(m0.x + mW, m0.y + meterH);
            mdl->AddRectFilled(m0, m1, IM_COL32(22, 22, 22, 255), 3.0f);
            auto segColor = [](float t) -> ImU32 {
                if (t >= 0.86f) return IM_COL32(220, 36, 32, 255);
                if (t >= 0.62f) return IM_COL32(230, 196, 32, 255);
                return IM_COL32(36, 196, 64, 255);
            };
            float levels[2] = {showL, showR};
            float gap = 3.0f;
            float barW = (mW - 16.0f - gap) * 0.5f;
            if (barW < 6.0f) barW = 6.0f;
            float x0 = m0.x + (mW - (barW * 2.0f + gap)) * 0.5f;
            float innerTop = m0.y + 5.0f;
            float innerBot = m1.y - 5.0f;
            float innerH = innerBot - innerTop;
            int segs = (int)(innerH / 4.0f);
            if (segs < 8) segs = 8;
            if (segs > 48) segs = 48;
            for (int ch = 0; ch < 2; ch++) {
                float bx = x0 + ch * (barW + gap);
                for (int s = 0; s < segs; s++) {
                    float t0 = (float)s / (float)segs;
                    float t1 = (float)(s + 1) / (float)segs;
                    bool on = levels[ch] >= t0 + 0.5f / (float)segs;
                    float y1 = innerBot - t0 * innerH;
                    float y0 = innerBot - t1 * innerH;
                    mdl->AddRectFilled(ImVec2(bx, y0 + 0.6f), ImVec2(bx + barW, y1 - 0.4f), on ? segColor(t0) : IM_COL32(40, 40, 40, 255));
                }
            }
            if (hold > 0.02f && innerH > 4.0f) {
                float hy = innerBot - std::min(1.0f, hold) * innerH;
                mdl->AddLine(ImVec2(x0, hy), ImVec2(x0 + barW * 2.0f + gap, hy), IM_COL32(245, 245, 245, 230), 1.4f);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Output");
            float faderH = ImGui::GetContentRegionAvail().y;
            if (faderH < 36.0f) faderH = 36.0f;
            float sliderW = 18.0f;
            ImGui::SetCursorPosX((mW - sliderW) * 0.5f);
            ImVec2 f0 = ImGui::GetCursorScreenPos();
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.10f, 0.10f, 0.10f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_SliderGrab, ImVec4(0.78f, 0.78f, 0.80f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ImVec4(0.92f, 0.92f, 0.94f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_GrabMinSize, 14.0f);
            bool moved = ImGui::VSliderFloat("##master", ImVec2(sliderW, faderH), &masterGain, 0.0f, 1.5f, "");
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(3);
            if (moved) {
                if (masterGain < 0.0f) masterGain = 0.0f;
                if (masterGain > 1.5f) masterGain = 1.5f;
#ifdef HAVE_FFMPEG
                ResetAudioSync();
#endif
            }
            ImVec2 f1 = ImGui::GetItemRectMax();
            float unity = 1.0f / 1.5f;
            float uy = f1.y - unity * (f1.y - f0.y);
            mdl->AddLine(ImVec2(f0.x - 7.0f, uy), ImVec2(f0.x - 2.0f, uy), IM_COL32(220, 220, 220, 220), 1.2f);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Master %d%%", (int)std::lround(masterGain * 100.0f));
            ImGui::EndChild();
        }
        ImGui::EndChild();

        if (openClipMenu) {
            ImGui::OpenPopup("clipctx");
            openClipMenu = false;
        }
        if (ImGui::BeginPopup("clipctx")) {
            if (contextClip >= 0 && contextClip < (int)clips.size()) {
                Clip& c = clips[contextClip];
                ImGui::TextUnformatted("Clip");
                ImGui::Separator();
                if (ImGui::MenuItem("Fade In", nullptr, &c.fadeIn)) {
                    bool v = c.fadeIn;
                    for (int i : selection)
                        if (i >= 0 && i < (int)clips.size()) clips[i].fadeIn = v;
                    shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
                    ResetAudioSync();
#endif
                }
                if (ImGui::MenuItem("Fade Out", nullptr, &c.fadeOut)) {
                    bool v = c.fadeOut;
                    for (int i : selection)
                        if (i >= 0 && i < (int)clips.size()) clips[i].fadeOut = v;
                    shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
                    ResetAudioSync();
#endif
                }
                if (ImGui::MenuItem("Mute", nullptr, &c.muted)) {
                    bool v = c.muted;
                    for (int i : selection)
                        if (i >= 0 && i < (int)clips.size()) clips[i].muted = v;
#ifdef HAVE_FFMPEG
                    ResetAudioSync();
#endif
                }
                if (ImGui::MenuItem("Channel up")) NudgeSelectionChannel(-1);
                if (ImGui::MenuItem("Channel down")) NudgeSelectionChannel(1);
                if (c.mediaId >= 0 && c.mediaId < (int)media.size() && media[c.mediaId].type != "audio") {
                    if (ImGui::MenuItem("Animation")) {
                        animClip = contextClip;
                        animTitle = -1;
                        animOpen = true;
                        openedPanelThisFrame = true;
                    }
                    if (ImGui::MenuItem("Transform")) {
                        xformClip = contextClip;
                        xformOpen = true;
                        openedPanelThisFrame = true;
                    }
                    if (ImGui::MenuItem("Color")) {
                        colorClip = contextClip;
                        colorOpen = true;
                        openedPanelThisFrame = true;
                    }
                    if (ImGui::BeginMenu("Video Effects")) {
                        if (!c.picFx.empty() && ImGui::MenuItem("Edit")) {
                            clipFxClip = contextClip;
                            clipFxOpen = true;
                            openedPanelThisFrame = true;
                        }
                        if (!c.picFx.empty()) ImGui::Separator();
                        bool full = (int)c.picFx.size() >= 8;
                        for (int kind = 0; kind < OverlayKindCount(); kind++) {
                            if (!ImGui::MenuItem(OverlayKindName(kind), nullptr, false, !full)) continue;
                            OverlayFx fx;
                            OverlayDefaults(fx, kind);
                            fx.duration = std::max(0.05f, c.duration);
                            c.picFx.push_back(fx);
                            clipFxClip = contextClip;
                            clipFxOpen = true;
                            openedPanelThisFrame = true;
                            full = (int)c.picFx.size() >= 8;
                        }
                        ImGui::EndMenu();
                    }
                    if (ImGui::MenuItem("Mask")) {
                        maskClip = contextClip;
                        maskWhich = 0;
                        maskOpen = true;
                        openedPanelThisFrame = true;
                    }
                }
                if (ImGui::BeginMenu("Speed")) {
                    const float speeds[] = {0.25f, 0.5f, 0.75f, 1.0f, 1.25f, 1.5f, 2.0f, 3.0f, 4.0f, 6.0f, 8.0f};
                    const char* labels[] = {"0.25x", "0.5x", "0.75x", "1.0x", "1.25x", "1.5x", "2x", "3x", "4x", "6x", "8x"};
                    for (int s = 0; s < 11; s++) {
                        bool on = !c.ramp && std::fabs(c.speed - speeds[s]) < 0.02f;
                        if (ImGui::MenuItem(labels[s], nullptr, on)) {
                            for (int i : selection)
                                if (i >= 0 && i < (int)clips.size()) SetClipSpeed(clips[i], speeds[s]);
                        }
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Reverse", nullptr, c.reverse)) {
                        bool next = !c.reverse;
                        for (int i : selection)
                            if (i >= 0 && i < (int)clips.size()) clips[i].reverse = next;
                        shownLocal = -1000.0f;
#ifdef HAVE_FFMPEG
                        if (player) player->lastPts = -1;
                        ResetAudioSync();
#endif
                    }
                    ImGui::Separator();
                    if (ImGui::MenuItem("Ramp...", nullptr, c.ramp)) {
                        rampClip = contextClip;
                        rampOpen = true;
                        openedPanelThisFrame = true;
                    }
                    ImGui::EndMenu();
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Audio Effects")) {
                    fxEdit = contextClip;
                    audioPanelOpen = true;
                    openedPanelThisFrame = true;
                }
            }
            ImGui::EndPopup();
        }

        busPanelHoldsMouse = false;
        if (busGradeOpen && contextBus >= 0 && contextBus < (int)bus.size()) {
            PlacePanel(0.0f);
            bool open = true;
            if (ClickOutsidePanels()) open = false;
            if (ImGui::Begin("Bus grade", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                BusSegment& s = bus[contextBus];
                ImGui::TextUnformatted("Bus grade");
                ImGui::Separator();
                ImGui::SliderFloat("Lightness", &s.lightness, -1.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Contrast", &s.contrast, -1.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Warmth", &s.warmth, -1.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Tint", &s.tint, -1.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Saturation", &s.saturation, -1.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Shadow", &s.shadow, -1.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Film grain", &s.grain, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Sharpen", &s.sharpen, 0.0f, 1.0f, "%.2f");
                ImGui::Separator();
                RunLook("grade",
                    [&](const std::string& p) { return WriteGradeLook(p, s); },
                    [&](const std::string& p) { return ReadGradeLook(p, s); });
                if (ImGui::Button("Reset")) {
                    s.lightness = s.contrast = s.warmth = s.tint = s.saturation = s.shadow = s.grain = s.sharpen = 0;
                }
                ImGui::SameLine();
                if (ImGui::Button("CP")) CopyBusGrade();
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copy this grade to the other SUB segments");
                ImGui::SameLine();
                if (ImGui::Button("Delete segment")) {
                    bus.erase(bus.begin() + contextBus);
                    selectedBus = -1;
                    contextBus = -1;
                    open = false;
                }
                ImVec2 w0 = ImGui::GetWindowPos();
                ImVec2 w1 = ImVec2(w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                busPanelRect = ImVec4(w0.x, w0.y, w1.x, w1.y);
                busPanelHoldsMouse = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                    || (ImGui::IsWindowFocused() && ImGui::IsAnyItemActive());
            }
            ImGui::End();
            if (!open) {
                busGradeOpen = false;
                busPanelHoldsMouse = false;
            }
        }

        ImGui::End();

        if (requestExport) {
            ImGui::OpenPopup("Export");
            requestExport = false;
        }
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        if (ImGui::BeginPopupModal("Export", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            ImGui::TextUnformatted(exOutKind == 1 ? "Export audio" : "Export video");
            ImGui::Separator();
            ImGui::TextUnformatted("Output");
            if (ImGui::RadioButton("Video", exOutKind == 0)) exOutKind = 0;
            ImGui::SameLine();
            if (ImGui::RadioButton("Audio MP3", exOutKind == 1)) exOutKind = 1;
            ImGui::Spacing();
            int ew = 0, eh = 0;
            int fps = 30;
            if (exOutKind == 0) {
            ImGui::TextUnformatted("Aspect");
            if (ImGui::RadioButton("16:9", exAspect == 0) && exAspect != 0) { exAspect = 0; RefitAutoGsImages(); }
            ImGui::SameLine();
            if (ImGui::RadioButton("9:16", exAspect == 1) && exAspect != 1) { exAspect = 1; RefitAutoGsImages(); }
            ImGui::SameLine();
            if (ImGui::RadioButton("1:1", exAspect == 2) && exAspect != 2) { exAspect = 2; RefitAutoGsImages(); }
            ImGui::SameLine();
            if (ImGui::RadioButton("4:3", exAspect == 3) && exAspect != 3) { exAspect = 3; RefitAutoGsImages(); }
            ImGui::SameLine();
            if (ImGui::RadioButton("3:4", exAspect == 4) && exAspect != 4) { exAspect = 4; RefitAutoGsImages(); }
            ImGui::Spacing();
            ImGui::TextUnformatted("Resolution");
            if (ImGui::RadioButton("720p", exRes == 0)) exRes = 0;
            ImGui::SameLine();
            if (ImGui::RadioButton("1376x768", exRes == 5)) exRes = 5;
            ImGui::SameLine();
            if (ImGui::RadioButton("1080p", exRes == 1)) exRes = 1;
            ImGui::SameLine();
            if (ImGui::RadioButton("2K", exRes == 2)) exRes = 2;
            ImGui::SameLine();
            if (ImGui::RadioButton("4K", exRes == 3)) exRes = 3;
            ImGui::SameLine();
            if (ImGui::RadioButton("8K", exRes == 4)) exRes = 4;
            ImGui::Spacing();
            ImGui::TextUnformatted("FPS");
            if (ImGui::RadioButton("24", exFpsIdx == 0)) exFpsIdx = 0;
            ImGui::SameLine();
            if (ImGui::RadioButton("30", exFpsIdx == 1)) exFpsIdx = 1;
            ImGui::SameLine();
            if (ImGui::RadioButton("50", exFpsIdx == 2)) exFpsIdx = 2;
            ImGui::SameLine();
            if (ImGui::RadioButton("60", exFpsIdx == 3)) exFpsIdx = 3;
            ImGui::SameLine();
            if (ImGui::RadioButton("72", exFpsIdx == 6)) exFpsIdx = 6;
            ImGui::SameLine();
            if (ImGui::RadioButton("120", exFpsIdx == 4)) exFpsIdx = 4;
            ImGui::SameLine();
            if (ImGui::RadioButton("240", exFpsIdx == 5)) exFpsIdx = 5;
            const int fpsVals[] = {24, 30, 50, 60, 120, 240, 72};
            fps = fpsVals[exFpsIdx < 0 || exFpsIdx > 6 ? 1 : exFpsIdx];
            bool highFps = fps >= 120;
            bool triple = fps == 72;
            ExportDims(exAspect, exRes, ew, eh);
            ImGui::Separator();
            ImGui::Text("Output: %d x %d   @ %d fps", ew, eh, fps);
            if (exRes == 3 || exRes == 4) ImGui::TextDisabled("4K and 8K take a long time.");
            ImGui::Checkbox("Frame interpolation", &exRife);
            if (exRife && triple)
                ImGui::TextDisabled("72 is multiplier 3 from a 24 fps render, ensemble on, like the ComfyUI graph. Subtitles are added after.");
            else if (exRife && highFps)
                ImGui::TextDisabled("120 and 240 are made with RIFE from a 60 fps render. Ensemble is on. Subtitles are added after.");
            else if (triple || highFps)
                ImGui::TextDisabled("72, 120, and 240 render every frame at that rate. Turn interpolation on to use RIFE.");
            else
                ImGui::TextDisabled("Renders the movie first, then fills frames on the GPU. Ensemble is on. 50 or 60 fps. Subtitles are added after.");
            ImGui::TextDisabled("%s", RifeProbe().detail.c_str());
            ImGui::Spacing();
            ImGui::TextUnformatted("Subtitles");
            if (ImGui::RadioButton("Embedded", exSubMode == 0)) exSubMode = 0;
            ImGui::SameLine();
            if (ImGui::RadioButton("SRT file", exSubMode == 1)) exSubMode = 1;
            ImGui::SameLine();
            if (ImGui::RadioButton("Both", exSubMode == 2)) exSubMode = 2;
            } else {
                ImGui::TextUnformatted("Timeline mix, 48 kHz stereo, 192 kbps.");
                ImGui::TextDisabled("Video, resolution and subtitles are not written.");
            }
            if (ImGui::Button("Choose file and export")) {
                ImGui::CloseCurrentPopup();
                if (exOutKind == 1) {
                    std::string out = SaveDialog(hwnd, "MP3 audio (*.mp3)\0*.mp3\0", "mp3", "Export Audio");
                    if (!out.empty()) {
#ifdef HAVE_FFMPEG
                        gExport.BeginMp3(out);
#else
                        previewStatus = "FFmpeg not linked";
#endif
                    }
                } else {
                std::string out = SaveDialog(hwnd, "MP4 video (*.mp4)\0*.mp4\0", "mp4", "Export Video");
                if (!out.empty()) {
                    if (exSubMode != 0) {
                        std::string srt = SwapExt(out, ".srt");
                        previewStatus = WriteSrt(srt) ? "SRT written" : "No subtitles for SRT";
                    }
#ifdef HAVE_FFMPEG
                    gExport.Begin(out, ew, eh, fps, exRife, exSubMode != 1);
#else
                    previewStatus = "FFmpeg not linked";
#endif
                }
                }
            }
            ImGui::SameLine();
            if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }

#ifdef HAVE_FFMPEG
        gRam.SetPaused(gExport.active || asrOn);
        if (!gExport.active && !asrOn) gRam.Tick(currentTime);
        if (gExport.active) {
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
            ImGui::Begin("Exporting", nullptr, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize);
            float p = gExport.total > 0 ? (float)gExport.frameIndex / (float)gExport.total : 0.0f;
            ImGui::ProgressBar(p, ImVec2(380, 0));
            ImGui::TextUnformatted(gExport.status.c_str());
            if (ImGui::Button("Cancel export")) gExport.Cancel();
            ImGui::End();
            bool gpu = gExport.phase == 1;
            bool audioOut = gExport.audioOnly;
            Uint32 slice = SDL_GetTicks();
            int guard = 0;
            int limit = audioOut ? 64 : (gpu ? 16 : (gExport.w * gExport.h >= 3840 * 2160 ? 1 : (gExport.w * gExport.h <= 1280 * 720 ? 4 : 2)));
            do {
                gExport.Step();
                guard++;
            } while (gExport.active && guard < limit && (audioOut ? SDL_GetTicks() - slice < 80 : (!gpu || SDL_GetTicks() - slice < 80)));
        } else if (!asrOn) {
            if (previewScrub && ImGui::IsMouseDown(0) && cinemaScrub1.x > cinemaScrub0.x + 1.0f) {
                float u = (io.MousePos.x - cinemaScrub0.x) / (cinemaScrub1.x - cinemaScrub0.x);
                if (u < 0) u = 0;
                if (u > 1) u = 1;
                SeekShown(u * cinemaSpan);
            }
            RoutePreviewClip(currentTime, topClip, previewPlate, driveClip);
            if (driveClip >= 0 && playingClip != driveClip) EnsurePlayerForClip(driveClip);
            SyncPreview(driveClip >= 0 ? driveClip : topClip, io.DeltaTime);
            SyncGreen();
            SyncExtraGreens();
            RoutePreviewClip(currentTime, topClip, previewPlate, driveClip);
            if (fxOther >= 0) {
                if (playingClip != driveClip) EnsurePlayerForClip(driveClip);
                SyncSide(fxOther, currentTime);
                ClipEffect* fx = FxFind(fxActiveId.c_str());
                if (fx) previewStatus += std::string(" | ") + fx->label();
            } else if (topClip >= 0 && playingClip != topClip) {
                EnsurePlayerForClip(topClip);
            }
            SyncBackground(topClip, previewPlate, driveClip);
            if (fxOther < 0) PrefetchUpcoming(topClip);
            StopIfFinished();
        }
        if (asrOn) AsrPump();
#else
        if (isPlaying && !draggingPlayhead && !previewScrub) currentTime += io.DeltaTime;
        StopIfFinished();
#endif

        gsPanelHolds = false;
        if (gsPanelOpen && gsPanelClip >= 0 && gsPanelClip < (int)clips.size() && IsGsTrack(clips[gsPanelClip].track)) {
            PlaceAtCursor();
            bool open = true;
            if (ClickOutsidePanels()) open = false;
            if (ImGui::Begin("Green screen", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                Clip& c = clips[gsPanelClip];
                ImGui::TextUnformatted("Green screen");
                ImGui::Separator();
                DrawPictureControls(c);
                ImGui::Separator();
                SliderTyped("Similarity", &c.keySim, -0.50f, 1.0f, "%.2f");
                SliderTyped("Softness", &c.keySoft, 0.0f, 1.0f, "%.2f");
                SliderTyped("Spill", &c.keySpill, 0.0f, 1.0f, "%.2f");
                SliderTyped("Opacity", &c.gsOpacity, 0.0f, 1.0f, "%.2f");
                ImGui::Separator();
                if (ImGui::Checkbox("Mute", &c.muted)) {
#ifdef HAVE_FFMPEG
                    ResetAudioSync();
#endif
                }
                if (ImGui::Button("Color")) {
                    colorClip = gsPanelClip;
                    colorOpen = true;
                    openedPanelThisFrame = true;
                }
                RunLook("gs",
                    [&](const std::string& p) { return WriteGsLook(p, c); },
                    [&](const std::string& p) { return ReadGsLook(p, c); });
                ImVec2 w0 = ImGui::GetWindowPos();
                gsPanelRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                gsPanelHolds = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                    || (ImGui::IsWindowFocused() && ImGui::IsAnyItemActive());
            }
            ImGui::End();
            if (!open) gsPanelOpen = false;
        }
        xformHolds = false;
        if (xformOpen) {
            if (xformClip < 0 || xformClip >= (int)clips.size()) { xformOpen = false; xformDrag = 0; }
            else {
                int mid = clips[xformClip].mediaId;
                bool picture = mid >= 0 && mid < (int)media.size() && media[mid].type != "audio";
                if (!picture) { xformOpen = false; xformDrag = 0; }
                else {
                    PlaceAtCursor();
                    bool open = true;
                    if (ClickOutsidePanels()) open = false;
                    if (ImGui::Begin("Transform", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                        ImGui::TextUnformatted("Transform");
                        ImGui::TextDisabled("Drag in the preview. Corner sizes, top handle rotates, right edge changes aspect.");
                        ImGui::Separator();
                        DrawPictureControls(clips[xformClip]);
                        RunLook("xform",
                            [&](const std::string& p) { return WriteXformLook(p, clips[xformClip]); },
                            [&](const std::string& p) { return ReadXformLook(p, clips[xformClip]); });
                        ImVec2 w0 = ImGui::GetWindowPos();
                        xformRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                        xformHolds = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                            || (GImGui->ActiveIdWindow == ImGui::GetCurrentWindow() && ImGui::IsAnyItemActive());
                    }
                    ImGui::End();
                    if (!open) { xformOpen = false; xformDrag = 0; }
                }
            }
        }
        subPanelHolds = false;
        if (subEditorOpen && editingSub >= 0 && editingSub < (int)subs.size()) {
            PlacePanel(0.0f);
            bool open = true;
            if (ClickOutsidePanels()) open = false;
            if (ImGui::Begin("Subtitle", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                ImGui::TextUnformatted("Subtitle text");
                ImGui::SetNextItemWidth(360);
                ImGui::InputText("##subtext", subEditBuf, sizeof(subEditBuf), ImGuiInputTextFlags_CallbackAlways, SubInputCallback);
                if (editingSub >= 0 && editingSub < (int)subs.size()) {
                    std::string visual = subEditBuf;
                    subs[editingSub].text = HasHebrew(visual) ? ReverseUtf8(visual) : visual;
                }
                ImVec2 w0 = ImGui::GetWindowPos();
                subPanelRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                subPanelHolds = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                    || (ImGui::IsWindowFocused() && ImGui::IsAnyItemActive());
            }
            ImGui::End();
            if (!open) {
                subEditorOpen = false;
                SplitLongSubs();
            }
        }
        titlePanelHolds = false;
        if (titleEditorOpen && selectedTitle >= 0 && selectedTitle < (int)titles.size()) {
            PlacePanel(0.0f);
            bool open = true;
            if (ClickOutsidePanels()) open = false;
            char titleBar[96];
            snprintf(titleBar, sizeof(titleBar), "%s###Title", TitleKindName(titles[selectedTitle].kind));
            if (ImGui::Begin(titleBar, &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                TitleCard& card = titles[selectedTitle];
                if (titleEditId != selectedTitle) {
                    LoadTitleField(0, card.text);
                    LoadTitleField(1, card.sub);
                    titleEditId = selectedTitle;
                }
                ImGui::TextUnformatted(TitleKindName(card.kind));
                ImGui::TextDisabled("Drag the words in the preview to place them.");
                ImGui::SetNextItemWidth(320);
                ImGui::InputText("Line##title1", titleBuf[0], sizeof(titleBuf[0]), ImGuiInputTextFlags_CallbackAlways, TitleInputCallback, (void*)(intptr_t)0);
                ImGui::SetNextItemWidth(320);
                ImGui::InputText("Line##title2", titleBuf[1], sizeof(titleBuf[1]), ImGuiInputTextFlags_CallbackAlways, TitleInputCallback, (void*)(intptr_t)1);
                std::string a = titleBuf[0];
                std::string b = titleBuf[1];
                card.text = HasHebrew(a) ? ReverseUtf8(a) : a;
                card.sub = HasHebrew(b) ? ReverseUtf8(b) : b;
                ImGui::ColorEdit3("Color", card.fill);
                ImGui::SliderFloat("Shadow", &card.shade, 0.0f, 1.0f, "%.2f");
                ImGui::SliderFloat("Thickness", &card.shadeThick, 0.0f, 3.0f, "%.2f");
                if (card.shadeThick < 0.0f) card.shadeThick = 0.0f;
                if (card.shadeThick > 3.0f) card.shadeThick = 3.0f;
                ImGui::SliderFloat("Border", &card.edgeAmt, 0.0f, 0.06f, "%.3f");
                ImGui::ColorEdit3("Border color", card.edge);
                ImGui::TextDisabled("Border is a soft edge. 0 is clean.");
                ImGui::SliderFloat("Size", &card.typeScale, 0.35f, 2.5f, "%.2f");
                if (card.typeScale < 0.35f) card.typeScale = 0.35f;
                if (card.typeScale > 2.5f) card.typeScale = 2.5f;
                ImGui::SliderFloat("Rotate", &card.rot, -180.0f, 180.0f, "%.0f");
                if (card.rot < -180.0f) card.rot = -180.0f;
                if (card.rot > 180.0f) card.rot = 180.0f;
                if (card.face < 0 || card.face >= kFaceCount) card.face = 0;
                DrawFacePicker(card.face);
                bool script = card.scriptLine != 0;
                if (ImGui::Checkbox("Script second line", &script)) card.scriptLine = script ? 1 : 0;
                ImGui::Separator();
                ImGui::TextUnformatted("Motion");
                DrawMotionFields(card.anim, card.animDir, card.animSpeed, card.animOut, card.animZoom, card.animSpin, card.animOpacity, card.animZoom0, card.animIn);
                ImVec2 w0 = ImGui::GetWindowPos();
                titlePanelRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                titlePanelHolds = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                    || (ImGui::IsWindowFocused() && ImGui::IsAnyItemActive());
            }
            ImGui::End();
            if (!open) titleEditorOpen = false;
        }
        animPanelHolds = false;
        if (animOpen && ((animTitle >= 0 && animTitle < (int)titles.size()) || (animClip >= 0 && animClip < (int)clips.size()))) {
            PlacePanel(0.0f);
            bool open = true;
            if (ClickOutsidePanels()) open = false;
            if (ImGui::Begin("Animation", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                if (animTitle >= 0 && animTitle < (int)titles.size()) {
                    TitleCard& card = titles[animTitle];
                    ImGui::TextDisabled("Title. Drag a card, or pick one here.");
                    DrawMotionFields(card.anim, card.animDir, card.animSpeed, card.animOut, card.animZoom, card.animSpin, card.animOpacity, card.animZoom0, card.animIn);
                } else {
                    Clip& c = clips[animClip];
                    ImGui::TextDisabled("Video and stills. Drag a card, or pick one here.");
                    DrawMotionFields(c.anim, c.animDir, c.animSpeed, c.animOut, c.animZoom, c.animSpin, c.animOpacity, c.animZoom0, c.animIn);
                }
                ImVec2 w0 = ImGui::GetWindowPos();
                animPanelRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                animPanelHolds = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                    || (ImGui::IsWindowFocused() && ImGui::IsAnyItemActive());
            }
            ImGui::End();
            if (!open) animOpen = false;
        } else if (!animOpen) {
            animPanelRect = ImVec4(0, 0, 0, 0);
        }
        if (subStyleOpen) {
            PlacePanel(390.0f);
            bool open = true;
            if (ClickOutsidePanels()) open = false;
            if (ImGui::Begin("Subtitle style", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                ImGui::TextUnformatted("All subtitles");
                ImGui::Separator();
                ImGui::ColorEdit3("Color", subStyle.text);
                ImGui::SliderFloat("Size", &subStyle.fontScale, 0.4f, 2.5f, "%.2f");
                ImGui::Checkbox("Border", &subStyle.border);
                ImGui::SliderFloat("Border size", &subStyle.borderPx, 0.0f, 6.0f, "%.1f");
                ImGui::ColorEdit3("Border color", subStyle.edge);
                ImGui::Checkbox("Background", &subStyle.background);
                ImGui::ColorEdit3("Background color", subStyle.bg);
                ImGui::SliderFloat("Background opacity", &subStyle.bgAlpha, 0.0f, 1.0f, "%.2f");
                RunLook("style",
                    [&](const std::string& p) { return WriteStyleLook(p, subStyle); },
                    [&](const std::string& p) { return ReadStyleLook(p, subStyle); });
                ImVec2 w0 = ImGui::GetWindowPos();
                subStyleRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                    || (ImGui::IsWindowFocused() && ImGui::IsAnyItemActive()))
                    subPanelHolds = true;
            }
            ImGui::End();
            if (!open) subStyleOpen = false;
        }
        if (audioPanelOpen) {
            if (fxEdit < 0 || fxEdit >= (int)clips.size()) audioPanelOpen = false;
            else {
                PlacePanel(0.0f);
                bool open = true;
                if (ClickOutsidePanels()) open = false;
                if (ImGui::Begin("Audio Effects", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                    Clip& c = clips[fxEdit];
                    ImGui::TextUnformatted("Audio Effects");
                    ImGui::Separator();
                    if (ImGui::Checkbox("EQ", &c.eqOn)) c.fx.clear();
                    const char* names[8] = {"60", "150", "400", "1k", "2.5k", "6k", "12k", "16k"};
                    for (int b = 0; b < 8; b++) {
                        ImGui::PushID(b);
                        ImGui::BeginGroup();
                        ImGui::VSliderFloat("##g", ImVec2(36, 140), &c.eqGain[b], -12.0f, 12.0f, "%.1f");
                        ImGui::TextUnformatted(names[b]);
                        ImGui::EndGroup();
                        if (b != 7) ImGui::SameLine();
                        ImGui::PopID();
                    }
                    ImGui::TextUnformatted("dB, low to high");
                    ImGui::Separator();
                    if (ImGui::Checkbox("Reverb", &c.reverbOn)) c.fx.clear();
                    ImGui::SliderFloat("Time", &c.reverbTime, 0.2f, 5.0f, "%.2f s");
                    if (ImGui::Checkbox("Delay", &c.delayOn)) c.fx.clear();
                    ImGui::SliderFloat("Tempo", &c.delayTempo, 40.0f, 240.0f, "%.0f BPM");
                    RunLook("audio",
                        [&](const std::string& p) { return WriteAudioLook(p, c); },
                        [&](const std::string& p) { return ReadAudioLook(p, c); });
                    ImVec2 w0 = ImGui::GetWindowPos();
                    audioPanelRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                }
                ImGui::End();
                if (!open) audioPanelOpen = false;
            }
        }
        if (rampOpen) {
            if (rampClip < 0 || rampClip >= (int)clips.size()) rampOpen = false;
            else {
                PlacePanel(0.0f);
                bool open = true;
                if (ClickOutsidePanels()) open = false;
                if (ImGui::Begin("Speed Ramp", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                    Clip& c = clips[rampClip];
                    ImGui::TextUnformatted("Speed Ramp");
                    ImGui::Separator();
                    bool on = c.ramp;
                    if (ImGui::Checkbox("On", &on))
                        ApplyRampShape(rampClip, on, c.rampIn, c.rampPeak, c.rampOut, c.rampAt);
                    ImGui::TextDisabled("Starts at Start, rises to Peak, returns to End.");
                    float prevIn = c.rampIn, prevPeak = c.rampPeak, prevOut = c.rampOut, prevAt = c.rampAt;
                    bool edited = false;
                    float inS = prevIn, peakS = prevPeak, outS = prevOut, at = prevAt;
                    float atPct = prevAt * 100.0f;
                    if (SliderTyped("Start", &inS, 0.25f, 8.0f, "%.2fx")) edited = true;
                    if (SliderTyped("Peak", &peakS, 0.25f, 8.0f, "%.2fx")) edited = true;
                    if (SliderTyped("End", &outS, 0.25f, 8.0f, "%.2fx")) edited = true;
                    if (SliderTyped("Peak at", &atPct, 8.0f, 92.0f, "%.0f%%")) {
                        at = atPct / 100.0f;
                        edited = true;
                    }
                    if (edited) ApplyRampShape(rampClip, true, inS, peakS, outS, at);
                    ImGui::Separator();
                    if (ImGui::Button("1 > 4 > 1")) ApplyRampShape(rampClip, true, 1.0f, 4.0f, 1.0f, 0.50f);
                    ImGui::SameLine();
                    if (ImGui::Button("0.5 > 4 > 0.5")) ApplyRampShape(rampClip, true, 0.5f, 4.0f, 0.5f, 0.50f);
                    if (ImGui::Button("1 > 8 > 1")) ApplyRampShape(rampClip, true, 1.0f, 8.0f, 1.0f, 0.50f);
                    ImGui::SameLine();
                    if (ImGui::Button("Slow out")) ApplyRampShape(rampClip, true, 1.0f, 1.0f, 0.25f, 0.20f);
                    float here = 0.0f;
                    if (currentTime >= c.startTime && currentTime < c.startTime + c.duration)
                        here = RampSpeedAt(c, currentTime - c.startTime);
                    else here = RampSpeedAt(c, 0.0f);
                    ImGui::Text("Now x%.2f   source %.2fs", here, SourceSpan(c));
                    ImVec2 w0 = ImGui::GetWindowPos();
                    rampRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                }
                ImGui::End();
                if (!open) rampOpen = false;
            }
        }
        colorHolds = false;
        if (colorOpen) {
            if (colorClip < 0 || colorClip >= (int)clips.size()) colorOpen = false;
            else {
                PlacePanel(0.0f);
                bool open = true;
                if (ClickOutsidePanels()) open = false;
                if (ImGui::Begin("Clip color", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                    Clip& c = clips[colorClip];
                    ImGui::TextUnformatted("Clip color");
                    ImGui::Separator();
                    DrawGradeSliders(c.gradeLight, c.gradeContrast, c.gradeWarm, c.gradeTint, c.gradeSat, c.gradeShadow, c.gradeGrain, c.gradeSharp);
                    RunLook("grade",
                        [&](const std::string& p) { return WriteGradeLook(p, ClipGradeOf(c)); },
                        [&](const std::string& p) {
                            BusSegment g = ClipGradeOf(c);
                            if (!ReadGradeLook(p, g)) return false;
                            StoreClipGrade(c, g);
                            return true;
                        });
                    if (ImGui::Button("Reset")) {
                        c.gradeLight = c.gradeContrast = c.gradeWarm = c.gradeTint = 0;
                        c.gradeSat = c.gradeShadow = c.gradeGrain = c.gradeSharp = 0;
                    }
                    ImVec2 w0 = ImGui::GetWindowPos();
                    colorRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                    colorHolds = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                        || (ImGui::IsWindowFocused() && ImGui::IsAnyItemActive());
                }
                ImGui::End();
                if (!open) colorOpen = false;
            }
        }
        ovPanelHolds = false;
        if (ovPanelOpen) {
            if (ovPanel < 0 || ovPanel >= (int)gOverlays.size()) ovPanelOpen = false;
            else {
                PlaceAtCursor();
                bool open = true;
                if (ClickOutsidePanels()) open = false;
                if (ImGui::Begin("Overlay", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                    OverlayFx& o = gOverlays[ovPanel];
                    DrawFxKnobs(o);
                    ImGui::TextUnformatted("Drag in the preview. Corner scales, top handle rotates.");
                    {
                        int recorded = 0;
                        for (int k = 0; k < 7; k++) recorded += (int)o.anim[k].size();
                        if (recorded > 0) ImGui::TextDisabled("%d recorded keys", recorded);
                    }
                    bool recLit = o.rec;
                    if (recLit) {
                        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.72f, 0.16f, 0.14f, 1.0f));
                        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.84f, 0.22f, 0.18f, 1.0f));
                        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.58f, 0.10f, 0.10f, 1.0f));
                    }
                    if (ImGui::Button("REC")) o.rec = !o.rec;
                    if (recLit) ImGui::PopStyleColor(3);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip(o.rec ? "Recording while Play is on" : "Record slider changes while Play is on");
                    ImGui::SameLine();
                    if (ImGui::Button("Reset")) OverlayResetAnim(o);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Clear every recorded change");
                    ImGui::SameLine();
                    if (ImGui::Button("Delete")) {
                        gOverlays.erase(gOverlays.begin() + ovPanel);
                        gOverlaySel = -1;
                        open = false;
                    }
                    RunFxLook(o);
                    ImVec2 w0 = ImGui::GetWindowPos();
                    ovPanelRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                    ovPanelHolds = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                        || (ImGui::IsWindowFocused() && ImGui::IsAnyItemActive());
                }
                ImGui::End();
                if (!open) ovPanelOpen = false;
            }
        }
        clipFxHolds = false;
        if (clipFxOpen) {
            if (clipFxClip < 0 || clipFxClip >= (int)clips.size() || clips[clipFxClip].track >= 3) clipFxOpen = false;
            else {
                PlacePanel(0.0f);
                bool open = true;
                if (ClickOutsidePanels()) open = false;
                Clip& card = clips[clipFxClip];
                for (OverlayFx& fx : card.picFx) {
                    fx.start = card.startTime;
                    fx.duration = std::max(0.05f, card.duration);
                }
                const char* head = card.picFx.size() == 1 ? OverlayKindName(card.picFx[0].kind) : "Video Effects";
                char titleBar[96];
                snprintf(titleBar, sizeof(titleBar), "%s###ClipFx", head);
                if (ImGui::Begin(titleBar, &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                    if (card.picFx.empty()) ImGui::TextDisabled("No effects on this clip");
                    for (int k = 0; k < (int)card.picFx.size();) {
                        ImGui::PushID(3000 + k);
                        DrawFxKnobs(card.picFx[k]);
                        if (ImGui::Button("Remove")) {
                            card.picFx.erase(card.picFx.begin() + k);
                            ImGui::PopID();
                            continue;
                        }
                        if (k + 1 < (int)card.picFx.size()) ImGui::Separator();
                        ImGui::PopID();
                        k++;
                    }
                    if ((int)card.picFx.size() < 8) {
                        ImGui::Separator();
                        if (ImGui::BeginCombo("Add effect", "Choose")) {
                            for (int kind = 0; kind < OverlayKindCount(); kind++) {
                                if (!ImGui::Selectable(OverlayKindName(kind))) continue;
                                OverlayFx fx;
                                OverlayDefaults(fx, kind);
                                fx.duration = std::max(0.05f, card.duration);
                                card.picFx.push_back(fx);
                            }
                            ImGui::EndCombo();
                        }
                    }
                    ImVec2 w0 = ImGui::GetWindowPos();
                    clipFxRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                    clipFxHolds = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                        || (ImGui::IsWindowFocused() && ImGui::IsAnyItemActive());
                }
                ImGui::End();
                if (!open) clipFxOpen = false;
            }
        }
        maskHolds = false;
        if (maskOpen) {
            if (maskClip < 0 || maskClip >= (int)clips.size() || clips[maskClip].track >= 3) maskOpen = false;
            else {
                PlacePanel(220.0f);
                bool open = true;
                if (ClickOutsidePanels()) open = false;
                Clip& card = clips[maskClip];
                if (ImGui::Begin("Mask###Mask", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                    if (card.masks.empty()) ImGui::TextDisabled("No mask on this clip");
                    for (int k = 0; k < (int)card.masks.size();) {
                        ImGui::PushID(4000 + k);
                        bool on = k == maskWhich;
                        if (ImGui::Selectable(MaskName(card.masks[k].kind), on)) maskWhich = k;
                        SliderTyped("Size", &card.masks[k].size, 0.08f, 1.6f, "%.2f");
                        SliderTyped("Aspect", &card.masks[k].aspect, 0.25f, 3.0f, "%.2f");
                        SliderTyped("Edge", &card.masks[k].feather, 0.0f, 0.45f, "%.2f");
                        SliderTyped("Border", &card.masks[k].border, 0.0f, 1.0f, "%.2f");
                        SliderTyped("Border Opacity", &card.masks[k].borderOp, 0.0f, 1.0f, "%.2f");
                        SliderTyped("Blur", &card.masks[k].blur, 0.0f, 1.0f, "%.2f");
                        SliderTyped("Position X", &card.masks[k].x, -1.5f, 1.5f, "%.2f");
                        SliderTyped("Position Y", &card.masks[k].y, -1.5f, 1.5f, "%.2f");
                        if (ImGui::Button("Remove")) {
                            card.masks.erase(card.masks.begin() + k);
                            if (maskWhich >= (int)card.masks.size()) maskWhich = (int)card.masks.size() - 1;
                            ImGui::PopID();
                            continue;
                        }
                        if (k + 1 < (int)card.masks.size()) ImGui::Separator();
                        ImGui::PopID();
                        k++;
                    }
                    if ((int)card.masks.size() < 4) {
                        ImGui::Separator();
                        ImGui::TextUnformatted("Add");
                        for (int kind = 0; kind < MaskShapeCount(); kind++) {
                            if (kind % 2 != 0) ImGui::SameLine();
                            if (ImGui::SmallButton(MaskName(kind))) {
                                ClipMask mk;
                                MaskDefaults(mk, kind);
                                card.masks.push_back(mk);
                                maskWhich = (int)card.masks.size() - 1;
                            }
                        }
                    }
                    ImGui::TextDisabled("Drag the shape in the preview.");
                    ImVec2 w0 = ImGui::GetWindowPos();
                    maskRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                    maskHolds = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)
                        || (ImGui::IsWindowFocused() && ImGui::IsAnyItemActive());
                }
                ImGui::End();
                if (!open) maskOpen = false;
            }
        }
        if (floatMediaOpen) {
            if (floatMedia < 0 || floatMedia >= (int)media.size()) floatMediaOpen = false;
            else {
                PlacePanel(0.0f);
                bool open = true;
                if (ImGui::Begin("Library clip", &open, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoCollapse)) {
                    MediaItem& m = media[floatMedia];
                    ImGui::TextUnformatted(m.name.c_str());
                    ImGui::Text("%.1fs   %s", m.duration, m.type.c_str());
                    ImVec2 box(440.0f, 248.0f);
                    ImGui::InvisibleButton("libview", box);
                    ImDrawList* fdl = ImGui::GetWindowDrawList();
                    ImVec2 a = ImGui::GetItemRectMin();
                    ImVec2 b = ImGui::GetItemRectMax();
                    fdl->AddRectFilled(a, b, IM_COL32(0, 0, 0, 255));
                    GLuint tex = m.thumb;
                    int tw = m.thumbW, th = m.thumbH;
#ifdef HAVE_FFMPEG
                    if (m.type != "audio") {
                        if (!playerLib) playerLib = new VideoPlayer();
                        if (libPlayId != floatMedia) {
                            libPlayId = floatMedia;
                            libClock = 0;
                            if (playerLib->Open(m.path)) playerLib->GrabFrame();
                        }
                        if (m.type == "video" && playerLib->hasFrame) {
                            libClock += ImGui::GetIO().DeltaTime;
                            int guard = 0;
                            while (guard < 3 && playerLib->lastPts >= 0.0 && playerLib->lastPts + 0.0008 < libClock) {
                                if (!playerLib->GrabFrame()) {
                                    playerLib->Seek(0);
                                    libClock = 0;
                                    playerLib->GrabFrame();
                                    break;
                                }
                                guard++;
                            }
                        }
                        if (playerLib->hasFrame && playerLib->texture) {
                            tex = playerLib->texture;
                            tw = playerLib->width;
                            th = playerLib->height;
                        }
                    }
#endif
                    if (tex && tw > 0 && th > 0) DrawThumb(fdl, a, b, a, b, tex, tw, th);
                    else fdl->AddText(ImVec2(a.x + 12, a.y + 12), IM_COL32(180, 180, 180, 255), m.type == "audio" ? "Audio" : "No picture");
                    ImVec2 w0 = ImGui::GetWindowPos();
                    floatMediaRect = ImVec4(w0.x, w0.y, w0.x + ImGui::GetWindowSize().x, w0.y + ImGui::GetWindowSize().y);
                }
                ImGui::End();
                if (!open) { floatMediaOpen = false; libPlayId = -1; }
            }
        }
        RestoreUiShield();
        if (fontAtlas.empty()) {
            ImGuiIO& fio = ImGui::GetIO();
            unsigned char* px = fio.Fonts->TexPixelsAlpha8;
            if (px && fio.Fonts->TexWidth > 1 && fio.Fonts->TexHeight > 1) {
                fontAtlasW = fio.Fonts->TexWidth;
                fontAtlasH = fio.Fonts->TexHeight;
                fontAtlas.assign(px, px + (size_t)fontAtlasW * fontAtlasH);
            }
        }
        DrawCinemaPreview();
        ImGui::Render();
        glViewport(0, 0, (int)io.DisplaySize.x, (int)io.DisplaySize.y);
        glClearColor(0.05f, 0.05f, 0.05f, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());

#ifdef HAVE_FFMPEG
        auto blitPreview = [&]() {
        glViewport(0, 0, (int)io.DisplaySize.x, (int)io.DisplaySize.y);
        glDisable(GL_SCISSOR_TEST);
        ImVec2 view0 = previewFrameValid ? previewFrameMin : previewMin;
        ImVec2 view1 = previewFrameValid ? previewFrameMax : previewMax;
        fitValid = false;
        recordFit = true;
        activeGrade = nullptr;
        previewGradeOn = false;
        previewGrade = BusSegment();
        if (topClip >= 0 && topClip < (int)clips.size()) previewGrade = ClipGradeOf(clips[topClip]);
        if (const BusSegment* bs = BusAt(currentTime)) AddGrade(previewGrade, *bs);
        previewGradeOn = BusActive(previewGrade);
        activeGrade = previewGradeOn ? &previewGrade : nullptr;
        auto paintClipFx = [&](int clip) {
            if (clip < 0 || clip >= (int)clips.size() || clips[clip].track >= 3 || clips[clip].picFx.empty()) return;
            std::vector<OverlayFx> timed;
            timed.reserve(clips[clip].picFx.size());
            for (OverlayFx o : clips[clip].picFx) {
                o.start = clips[clip].startTime;
                o.duration = std::max(0.05f, clips[clip].duration);
                timed.push_back(std::move(o));
            }
            int screenW = (int)io.DisplaySize.x;
            int screenH = (int)io.DisplaySize.y;
            int rx = (int)std::floor(view0.x);
            int ry = (int)std::floor(view0.y);
            int rw = (int)std::ceil(view1.x) - rx;
            int rh = (int)std::ceil(view1.y) - ry;
            if (rw < 2 || rh < 2 || screenW < 2 || screenH < 2) return;
            if (rx < 0) { rw += rx; rx = 0; }
            if (ry < 0) { rh += ry; ry = 0; }
            if (rx + rw > screenW) rw = screenW - rx;
            if (ry + rh > screenH) rh = screenH - ry;
            if (rw < 2 || rh < 2) return;
            int gy = screenH - (ry + rh);
            if (gy < 0) gy = 0;
            if (!SaveViewTex(rx, gy, rw, rh)) return;
            OverlayDrawList((float)rx, (float)ry, (float)(rx + rw), (float)(ry + rh), currentTime, screenW, screenH, timed);
            if (pglUseProgram) pglUseProgram(0);
            Clip posed = clips[clip];
            float cover = 1.0f;
            PoseClip(posed, currentTime, posed.gsX, posed.gsY, posed.gsScale, posed.gsAspect, posed.gsRot, cover);
            ImVec2 boxA, boxB, q[4];
            FitAspectBox(view0, view1, ClipPixelAspect(clip), boxA, boxB);
            PictureCorners(boxA, boxB, posed.gsX, posed.gsY, posed.gsScale, posed.gsAspect, posed.gsRot, q);
            RestoreViewOutside(rx, ry, rw, rh, gy, screenW, screenH, q, clip, view0, view1);
        };
        bool drewBgFx = false;
        if (fxOther < 0 && bgShowN == 2) {
            int ba = -1, bb = -1;
            float bp = 0;
            std::string bid;
            if (TransitionForClip(bgShow[1], currentTime, ba, bb, bp, bid)
                && ((ba == bgShow[0] && bb == bgShow[1]) || (ba == bgShow[1] && bb == bgShow[0]))) {
                auto takeBg = [&](int clip, GLuint& tex, int& tw, int& th) -> bool {
                    tex = 0; tw = 0; th = 0;
                    if (clip < 0 || clip >= (int)clips.size()) return false;
                    if (clip == playingClipUnder && playerUnder && playerUnder->hasFrame && playerUnder->texture) {
                        tex = playerUnder->texture; tw = playerUnder->width; th = playerUnder->height; return true;
                    }
                    if (clip == playingClipB && playerB && playerB->hasFrame && playerB->texture) {
                        tex = playerB->texture; tw = playerB->width; th = playerB->height; return true;
                    }
                    if (clip == playingClip && player && player->hasFrame && player->texture) {
                        tex = player->texture; tw = player->width; th = player->height; return true;
                    }
                    int mid = clips[clip].mediaId;
                    if (mid >= 0 && mid < (int)media.size() && media[mid].thumb) {
                        tex = media[mid].thumb; tw = media[mid].thumbW; th = media[mid].thumbH; return tex != 0;
                    }
                    return false;
                };
                GLuint ta = 0, tb = 0;
                int aw = 0, ah = 0, bw = 0, bh = 0;
                if (takeBg(ba, ta, aw, ah) && takeBg(bb, tb, bw, bh)) {
                    FxLook look;
                    FxEvaluate(bid.c_str(), bp, look);
                    bool rec = recordFit;
                    recordFit = false;
                    const BusSegment* savedGrade = activeGrade;
                    activeGrade = nullptr;
                    BlitFxPair(view0, view1, ta, aw, ah, tb, bw, bh, look, &clips[ba], &clips[bb]);
                    activeGrade = savedGrade;
                    recordFit = rec;
                    drewBgFx = true;
                }
            }
        }
        if (!drewBgFx)
            for (int bi = 0; bi < bgShowN; bi++) {
                DrawBackgroundClip(bgShow[bi], view0, view1);
                paintClipFx(bgShow[bi]);
            }
        if (fxOther >= 0 && player && playerB && player->hasFrame && playerB->hasFrame && player->texture && playerB->texture) {
            int drawA = -1, drawB = -1;
            float prog = 0;
            std::string id;
            if (TransitionForClip(topClip, currentTime, drawA, drawB, prog, id)) {
                FxLook look;
                FxEvaluate(id.c_str(), prog, look);
                auto take = [&](int clip, GLuint& tex, int& w, int& h) -> bool {
                    if (clip >= 0 && playingClip == clip && player && player->hasFrame && player->texture) {
                        tex = player->texture; w = player->width; h = player->height; return true;
                    }
                    if (clip >= 0 && playingClipB == clip && playerB && playerB->hasFrame && playerB->texture) {
                        tex = playerB->texture; w = playerB->width; h = playerB->height; return true;
                    }
                    return false;
                };
                GLuint texA = 0, texB = 0;
                int aw = 0, ah = 0, bw = 0, bh = 0;
                bool gotA = take(drawA, texA, aw, ah);
                bool gotB = take(drawB, texB, bw, bh);
                if (!gotA && player && player->hasFrame && player->texture && playingClip != drawB) {
                    texA = player->texture; aw = player->width; ah = player->height; gotA = true;
                }
                if (!gotB && playerB && playerB->hasFrame && playerB->texture && playingClipB != drawA) {
                    texB = playerB->texture; bw = playerB->width; bh = playerB->height; gotB = playerB->texture != 0;
                }
                if (gotA) {
                    BlitFxPair(view0, view1, texA, aw, ah, texB, bw, bh, look,
                               (drawA >= 0 && drawA < (int)clips.size()) ? &clips[drawA] : nullptr,
                               (drawB >= 0 && drawB < (int)clips.size()) ? &clips[drawB] : nullptr);
                }
            } else if (player && player->hasFrame && player->texture) {
                const Clip* pc = nullptr;
                int pic = (playingClip >= 0 && playingClip < (int)clips.size()) ? playingClip : topClip;
                if (pic >= 0 && pic < (int)clips.size()) pc = &clips[pic];
                float cover = pc ? OpacityAt(*pc, currentTime - pc->startTime) : 1.0f;
                float ox = pc ? pc->gsX : 0.0f;
                float oy = pc ? pc->gsY : 0.0f;
                float sc = pc ? pc->gsScale : 1.0f;
                float asp = pc ? pc->gsAspect : 1.0f;
                float rot = pc ? pc->gsRot : 0.0f;
                if (pc) PoseClip(*pc, currentTime, ox, oy, sc, asp, rot, cover);
                bool png = pc && ClipUsesPngAlpha(*pc);
                BlitVideo(view0, view1, player->texture, player->width, player->height, view0, view1,
                          ox, oy, sc, asp, rot, png || (pc && !pc->masks.empty()), cover, pc ? pc->gsShade : 0.0f, pc ? pc->gsShadeSize : 0.0f,
                          (pc && !pc->masks.empty()) ? pc->masks.data() : nullptr, pc ? (int)pc->masks.size() : 0);
            }
        } else if (player && player->hasFrame && player->texture) {
            const Clip* pc = nullptr;
            int pic = (playingClip >= 0 && playingClip < (int)clips.size()) ? playingClip : topClip;
            if (pic >= 0 && pic < (int)clips.size()) pc = &clips[pic];
            float cover = pc ? OpacityAt(*pc, currentTime - pc->startTime) : 1.0f;
            float ox = pc ? pc->gsX : 0.0f;
            float oy = pc ? pc->gsY : 0.0f;
            float sc = pc ? pc->gsScale : 1.0f;
            float asp = pc ? pc->gsAspect : 1.0f;
            float rot = pc ? pc->gsRot : 0.0f;
            if (pc) PoseClip(*pc, currentTime, ox, oy, sc, asp, rot, cover);
            bool png = pc && ClipUsesPngAlpha(*pc);
            BlitVideo(view0, view1, player->texture, player->width, player->height, view0, view1,
                      ox, oy, sc, asp, rot, png || (pc && !pc->masks.empty()), cover, pc ? pc->gsShade : 0.0f, pc ? pc->gsShadeSize : 0.0f,
                      (pc && !pc->masks.empty()) ? pc->masks.data() : nullptr, pc ? (int)pc->masks.size() : 0);
        }
        paintClipFx(topClip);
        activeGrade = nullptr;
        recordFit = false;
        auto blitGs = [&](int clip, VideoPlayer* pl) {
            if (clip < 0 || clip >= (int)clips.size()) return;
            GLuint tex = 0;
            int tw = 0, th = 0;
            if (pl && pl->hasFrame && pl->texture) {
                tex = pl->texture;
                tw = pl->width;
                th = pl->height;
            } else {
                int mid = clips[clip].mediaId;
                if (mid >= 0 && mid < (int)media.size() && media[mid].thumb) {
                    tex = media[mid].thumb;
                    tw = media[mid].thumbW;
                    th = media[mid].thumbH;
                }
            }
            if (tex && tw > 0 && th > 0) {
                ImVec2 a = fitValid ? fitA : view0;
                ImVec2 b = fitValid ? fitB : view1;
                const Clip& gc = clips[clip];
                float gsCover = gc.gsOpacity * OpacityAt(gc, currentTime - gc.startTime);
                float ox = gc.gsX, oy = gc.gsY, sc = gc.gsScale, asp = gc.gsAspect, rot = gc.gsRot;
                PoseClip(gc, currentTime, ox, oy, sc, asp, rot, gsCover);
                BlitKeyed(a, b, tex, gc.keySim, gc.keySoft, gc.keySpill, ox, oy, sc, gsCover, asp, rot, gc.gsShade, gc.gsShadeSize);
                if (!fitValid) { fitA = a; fitB = b; fitValid = true; }
            }
        };
        for (int s = gExtraGs - 1; s >= 0; s--) blitGs(gsMoreDraw[s], gsMore[s]);
        blitGs(gsDrawClip, playerGS);
        for (const auto& tb : thumbBlits)
            BlitVideo(tb.a, tb.b, tb.tex, tb.w, tb.h, tb.c0, tb.c1);
        if (pglUseProgram) pglUseProgram(0);
        bool laneMask = false;
        int mrx = 0, mry = 0, mrw = 0, mrh = 0, mgy = 0, msw = 0, msh = 0;
        ImVec2 mq[4];
        if (topClip >= 0 && topClip < (int)clips.size()
            && (ClipLeavesGap(topClip, 1.0f) || !clips[topClip].masks.empty())) {
            for (const OverlayFx& o : gOverlays) {
                if (currentTime >= o.start && currentTime < o.start + o.duration) { laneMask = true; break; }
            }
        }
        if (laneMask) {
            msw = (int)io.DisplaySize.x;
            msh = (int)io.DisplaySize.y;
            mrx = (int)std::floor(view0.x);
            mry = (int)std::floor(view0.y);
            mrw = (int)std::ceil(view1.x) - mrx;
            mrh = (int)std::ceil(view1.y) - mry;
            if (mrx < 0) { mrw += mrx; mrx = 0; }
            if (mry < 0) { mrh += mry; mry = 0; }
            if (mrx + mrw > msw) mrw = msw - mrx;
            if (mry + mrh > msh) mrh = msh - mry;
            mgy = msh - (mry + mrh);
            if (mgy < 0) mgy = 0;
            if (mrw < 2 || mrh < 2 || !SaveViewTex(mrx, mgy, mrw, mrh)) laneMask = false;
            else {
                Clip posed = clips[topClip];
                float cover = 1.0f;
                PoseClip(posed, currentTime, posed.gsX, posed.gsY, posed.gsScale, posed.gsAspect, posed.gsRot, cover);
                ImVec2 boxA, boxB;
                FitAspectBox(view0, view1, ClipPixelAspect(topClip), boxA, boxB);
                PictureCorners(boxA, boxB, posed.gsX, posed.gsY, posed.gsScale, posed.gsAspect, posed.gsRot, mq);
            }
        }
        OverlayDrawGL(view0.x, view0.y, view1.x, view1.y, currentTime, (int)io.DisplaySize.x, (int)io.DisplaySize.y);
        if (laneMask) RestoreViewOutside(mrx, mry, mrw, mrh, mgy, msw, msh, mq, topClip, view0, view1);
        if (pglUseProgram) pglUseProgram(0);
        if (previewPlate >= 0 && previewPlate < (int)clips.size()) {
            int mid = clips[previewPlate].mediaId;
            if (mid >= 0 && mid < (int)media.size() && media[mid].thumb) {
                const Clip& pc = clips[previewPlate];
                float cover = OpacityAt(pc, currentTime - pc.startTime);
                float ox = pc.gsX, oy = pc.gsY, sc = pc.gsScale, asp = pc.gsAspect, rot = pc.gsRot;
                PoseClip(pc, currentTime, ox, oy, sc, asp, rot, cover);
                BlitVideo(view0, view1, media[mid].thumb, media[mid].thumbW, media[mid].thumbH, view0, view1,
                          ox, oy, sc, asp, rot, true, cover, pc.gsShade, pc.gsShadeSize,
                          pc.masks.empty() ? nullptr : pc.masks.data(), (int)pc.masks.size());
            }
        }
        DrawMaskGuides(view0, view1);
        DrawPreviewTitles(view0, view1);
        DrawPreviewSubs(view0, view1);
        if (previewFrameValid) {
            if (pglUseProgram) pglUseProgram(0);
            glDisable(GL_TEXTURE_2D);
            glDisable(GL_DEPTH_TEST);
            glDisable(GL_BLEND);
            glDisable(GL_SCISSOR_TEST);
            glMatrixMode(GL_PROJECTION);
            glPushMatrix();
            glLoadIdentity();
            glOrtho(0, io.DisplaySize.x, io.DisplaySize.y, 0, -1, 1);
            glMatrixMode(GL_MODELVIEW);
            glPushMatrix();
            glLoadIdentity();
            glColor3f(0.f, 0.f, 0.f);
            auto fill = [](float x0, float y0, float x1, float y1) {
                if (x1 - x0 < 0.5f || y1 - y0 < 0.5f) return;
                glBegin(GL_QUADS);
                glVertex2f(x0, y0);
                glVertex2f(x1, y0);
                glVertex2f(x1, y1);
                glVertex2f(x0, y1);
                glEnd();
            };
            fill(previewMin.x, previewMin.y, previewFrameMin.x, previewMax.y);
            fill(previewFrameMax.x, previewMin.y, previewMax.x, previewMax.y);
            fill(std::max(previewMin.x, previewFrameMin.x), previewMin.y, std::min(previewMax.x, previewFrameMax.x), previewFrameMin.y);
            fill(std::max(previewMin.x, previewFrameMin.x), previewFrameMax.y, std::min(previewMax.x, previewFrameMax.x), previewMax.y);
            glColor3f(0.86f, 0.86f, 0.86f);
            glLineWidth(2.0f);
            glBegin(GL_LINE_LOOP);
            glVertex2f(previewFrameMin.x, previewFrameMin.y);
            glVertex2f(previewFrameMax.x, previewFrameMin.y);
            glVertex2f(previewFrameMax.x, previewFrameMax.y);
            glVertex2f(previewFrameMin.x, previewFrameMax.y);
            glEnd();
            glLineWidth(1.0f);
            glColor3f(1, 1, 1);
            glPopMatrix();
            glMatrixMode(GL_PROJECTION);
            glPopMatrix();
            glMatrixMode(GL_MODELVIEW);
        }
        DrawCenterGuides();
        DrawXformChrome(topClip, previewPlate);
        };
        blitPreview();
#endif
        RenderFloatingOnTop();
#ifdef HAVE_FFMPEG
        if (previewCinema) {
            RenderWindowOnTop("##previewdim");
            RenderWindowOnTop("##previewstage");
            blitPreview();
        }
#endif
        UpdateTitlePlace();
        DrawCenterGuides();
        if (undoRequest > 0) PerformUndo();
        else UndoTick();
        SDL_GL_SwapWindow(window);
    }

#ifdef HAVE_FFMPEG
    OverlayStop();
    gRam.Stop();
    if (gExport.active) gExport.Cancel();
    if (player) { delete player; player = nullptr; }
    if (playerB) { delete playerB; playerB = nullptr; }
    if (playerUnder) { delete playerUnder; playerUnder = nullptr; }
    if (playerNext) { delete playerNext; playerNext = nullptr; }
    if (playerGS) { delete playerGS; playerGS = nullptr; }
    for (int s = 0; s < 5; s++) { if (gsMore[s]) { delete gsMore[s]; gsMore[s] = nullptr; } }
    if (playerLib) { delete playerLib; playerLib = nullptr; }
    for (auto& a : audioSrcs) CloseAudioSrc(a);
    audioSrcs.clear();
    if (audioDev) SDL_CloseAudioDevice(audioDev);
#endif
#ifdef _WIN32
    CoUninitialize();
#endif
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_GL_DeleteContext(gl_context);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
