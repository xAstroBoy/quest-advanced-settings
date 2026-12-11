// ============================================================================
//  features/xrspace.cpp — OpenVR-Advanced-Settings-style space tools for OpenXR apps.
//
//  What OVR Advanced Settings does on SteamVR by moving the chaperone universe, this does
//  inside each OpenXR application: every pose the app is given is expressed in a play space
//  that we move.     game = Ry(yaw) * real + offset
//
//    height / position / rotation offset   static values from the control panel
//    space drag      hold a bound input, the world follows that hand
//    space turn      hold a bound input, the world rotates with that hand
//    snap turn       bound inputs, fixed angle, pivoting on the head
//    fling           momentum kept when a drag is released (strength, friction)
//    gravity         pulls the dragged/flung offset back down to the floor height
//    height toggle   a second height offset flipped by a bound input (sit/stand)
//
//  HOW IT GETS IN. Every OpenXR app on the headset ships its own libopenxr_loader.so and
//  calls OpenXR through it. The Vector framework gives a module's native library a hook
//  function and a callback for every library the process loads (the LSPosed "native_init"
//  API), so when the loader appears we wrap its exported entry points:
//
//    xrCreateReferenceSpace / xrCreateActionSpace   remember which spaces are play-space
//                                                   references and which are devices
//    xrLocateSpace / xrLocateViews / hand joints    apply the transform (or its inverse,
//                                                   depending on which side is the reference)
//    xrEndFrame                                     put the app's layer poses back into the
//                                                   runtime's real space, or reprojection
//                                                   would fight the offset
//    xrSuggestInteractionProfileBindings /          add our own action set (trigger, grip,
//    xrAttachSessionActionSets / xrSyncActions      face buttons, stick click, grip pose) next
//                                                   to the app's, since OpenXR lets a session
//                                                   attach action sets exactly once
//    xrWaitFrame                                    once per frame: read inputs, run the
//                                                   drag / turn / fling / gravity step, latch
//                                                   the transform used until the next frame
//
//  Nothing is patched on disk and the runtime is untouched; with every offset at zero and
//  nothing bound, each wrapper is a pass-through.
//
//  The OpenXR types below are the subset of openxr.h this file needs, declared here because
//  the NDK does not ship the header. Layouts and enum values are from the OpenXR 1.0 spec.
// ============================================================================
#define LOG_TAG "QAS-XrSpace"
#include "hookutil.h"
#include <dlfcn.h>
#include <link.h>
#include <math.h>
#include <pthread.h>
#include <time.h>
#include <atomic>

namespace {

// ── OpenXR subset ─────────────────────────────────────────────────────────────
typedef int32_t  XrResult;
typedef uint64_t XrHandle;      // XrInstance / XrSession / XrSpace / XrAction / XrActionSet (pointers on 64-bit)
typedef uint64_t XrPath;
typedef int64_t  XrTime;
typedef uint32_t XrBool32;
typedef void (*XrVoidFn)(void);

enum : int32_t {
    T_VIEW_LOCATE_INFO = 6, T_VIEW = 7, T_ACTION_STATE_BOOLEAN = 23, T_ACTION_STATE_FLOAT = 24,
    T_ACTION_SET_CREATE_INFO = 28, T_ACTION_CREATE_INFO = 29, T_LAYER_PROJECTION = 35, T_LAYER_QUAD = 36,
    T_REFERENCE_SPACE_CREATE_INFO = 37, T_ACTION_SPACE_CREATE_INFO = 38, T_SPACE_LOCATION = 42,
    T_SPACE_VELOCITY = 43, T_INTERACTION_PROFILE_SUGGESTED_BINDING = 51, T_ACTION_STATE_GET_INFO = 58,
    T_SESSION_ACTION_SETS_ATTACH_INFO = 60, T_ACTIONS_SYNC_INFO = 61,
    T_LAYER_CUBE = 1000006000, T_LAYER_CYLINDER = 1000017000, T_LAYER_EQUIRECT = 1000018000,
    T_LAYER_EQUIRECT2 = 1000091000,
};
enum : int32_t { REF_VIEW = 1, REF_LOCAL = 2, REF_STAGE = 3 };               // + LOCAL_FLOOR / UNBOUNDED extensions
enum : int32_t { ACT_BOOLEAN = 1, ACT_FLOAT = 2, ACT_POSE = 4 };
static const uint64_t LOC_ORIENTATION_VALID = 1, LOC_POSITION_VALID = 2;

struct V3 { float x, y, z; };
struct Q4 { float x, y, z, w; };
struct Pose { Q4 q; V3 p; };
struct Fov { float l, r, u, d; };

struct SpaceLocation { int32_t type; const void* next; uint64_t flags; Pose pose; };
struct SpaceVelocity { int32_t type; void* next; uint64_t flags; V3 linear; V3 angular; };
struct ViewLocateInfo { int32_t type; const void* next; int32_t viewConfig; XrTime time; XrHandle space; };
struct View { int32_t type; void* next; Pose pose; Fov fov; };
struct RefSpaceCreateInfo { int32_t type; const void* next; int32_t refType; Pose pose; };
struct ActionSpaceCreateInfo { int32_t type; const void* next; XrHandle action; XrPath subaction; Pose pose; };
struct FrameState { int32_t type; void* next; XrTime predictedDisplayTime; int64_t period; XrBool32 shouldRender; };
struct LayerHeader { int32_t type; const void* next; uint64_t flags; XrHandle space; };
struct SubImage { XrHandle swapchain; int32_t x, y, w, h; uint32_t arrayIndex; };
struct ProjectionView { int32_t type; const void* next; Pose pose; Fov fov; SubImage sub; };
struct LayerProjection { LayerHeader h; uint32_t viewCount; const ProjectionView* views; };
struct LayerPosed { LayerHeader h; int32_t eye; SubImage sub; Pose pose; float extra[4]; };   // quad / cylinder / equirect(2)
struct LayerCube { LayerHeader h; int32_t eye; XrHandle swapchain; uint32_t arrayIndex; Q4 orientation; };
struct FrameEndInfo { int32_t type; const void* next; XrTime displayTime; int32_t blend; uint32_t layerCount; const LayerHeader* const* layers; };
struct ActionSetCreateInfo { int32_t type; const void* next; char name[64]; char localized[128]; uint32_t priority; };
struct ActionCreateInfo { int32_t type; const void* next; char name[64]; int32_t actionType; uint32_t countSubactionPaths; const XrPath* subactionPaths; char localized[128]; };
struct SuggestedBinding { XrHandle action; XrPath binding; };
struct ProfileSuggestedBinding { int32_t type; const void* next; XrPath profile; uint32_t count; const SuggestedBinding* bindings; };
struct AttachInfo { int32_t type; const void* next; uint32_t count; const XrHandle* sets; };
struct ActiveActionSet { XrHandle set; XrPath subaction; };
struct SyncInfo { int32_t type; const void* next; uint32_t count; const ActiveActionSet* sets; };
struct ActionStateGetInfo { int32_t type; const void* next; XrHandle action; XrPath subaction; };
struct ActionStateFloat { int32_t type; void* next; float current; XrBool32 changed; XrTime lastChange; XrBool32 active; };
struct ActionStateBoolean { int32_t type; void* next; XrBool32 current; XrBool32 changed; XrTime lastChange; XrBool32 active; };
struct HandJointsLocateInfo { int32_t type; const void* next; XrHandle baseSpace; XrTime time; };
struct HandJointLocation { uint64_t flags; Pose pose; float radius; };
struct HandJointLocations { int32_t type; void* next; XrBool32 active; uint32_t jointCount; HandJointLocation* joints; };

// ── math ────────────────────────────────────────────────────────────────────
static inline V3 add(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
static inline V3 sub(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static inline V3 mul(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
static inline V3 rotY(V3 v, float a) { float c = cosf(a), s = sinf(a); return { c * v.x + s * v.z, v.y, -s * v.x + c * v.z }; }
static inline Q4 qmul(Q4 a, Q4 b) {
    return { a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
             a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z };
}
static inline Q4 qyaw(float a) { return { 0.f, sinf(a * 0.5f), 0.f, cosf(a * 0.5f) }; }
static inline V3 qrot(Q4 q, V3 v) {
    V3 u = { q.x, q.y, q.z };
    V3 c1 = { u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x };
    V3 c2 = { u.y * c1.z - u.z * c1.y, u.z * c1.x - u.x * c1.z, u.x * c1.y - u.y * c1.x };
    return add(v, add(mul(c1, 2.f * q.w), mul(c2, 2.f)));
}
// heading of a device: yaw of its forward (-Z) axis around +Y
static inline float heading(Q4 q) { V3 f = qrot(q, { 0.f, 0.f, -1.f }); return atan2f(-f.x, -f.z); }

struct Xf { float yaw; V3 o; };                                   // game = Ry(yaw) * real + o
static inline Pose apply(const Xf& t, Pose p)     { return { qmul(qyaw(t.yaw), p.q), add(rotY(p.p, t.yaw), t.o) }; }
static inline Pose applyInv(const Xf& t, Pose p)  { return { qmul(qyaw(-t.yaw), p.q), rotY(sub(p.p, t.o), -t.yaw) }; }
// a play-space reference expressed in a device frame: compose with T^-1 on the right
static inline Pose applyRight(const Xf& t, Pose p) {
    V3 ti = mul(rotY(t.o, -t.yaw), -1.f);
    return { qmul(p.q, qyaw(-t.yaw)), add(p.p, qrot(p.q, ti)) };
}
static inline bool isIdentity(const Xf& t) { return t.yaw == 0.f && t.o.x == 0.f && t.o.y == 0.f && t.o.z == 0.f; }

// ── settings (written by the control panel, read once per frame) ─────────────────
// A binding is hand*10 + input: hand 1 = left, 2 = right; input 1 trigger, 2 grip,
// 3 lower face button (X / A), 4 upper face button (Y / B), 5 thumbstick click. 0 = unbound.
struct Settings {
    std::atomic<float> enabled{1.f};
    std::atomic<float> offx{0.f}, height{0.f}, offz{0.f}, yawdeg{0.f};
    std::atomic<float> drag_a{0.f}, drag_b{0.f};          // two drag bindings (usually one per hand)
    std::atomic<float> turn_a{0.f}, turn_b{0.f};
    std::atomic<float> snap_left{0.f}, snap_right{0.f}, snap_angle{45.f};
    std::atomic<float> fling{0.f}, fling_strength{1.f}, friction{0.f};
    std::atomic<float> gravity{0.f}, gravity_strength{9.8f};
    std::atomic<float> htoggle{0.f}, htoggle_offset{-0.5f};
    std::atomic<float> drag_scale{1.f};
    std::atomic<float> sim{0.f};                          // self-test bitmask, see step()
    std::atomic<float> brightness{1.f}, color_r{1.f}, color_g{1.f}, color_b{1.f};   // picture gain, 1 = untouched
    std::atomic<float> statics{1.f};                      // apply the fixed height / offset / rotation in this process
    std::atomic<float> noxf{0.f};                         // never transform this process's play space (home shell)
    std::atomic<float> keepquads{0.f};                    // leave flat panel layers untouched (home shell)
    std::atomic<float> ptt{0.f};                        // push-to-talk binding: mic is live only while held
    std::atomic<float> bound_warn{0.f};                   // warn when the head is this close (m) to the boundary; 0 = off
} S;
// What the Java side polls (Entry.Poller): bit 0 push-to-talk is bound, bit 1 it is held,
// bit 2 the head is inside the boundary warning distance.
static std::atomic<int> g_poll{0};
static std::atomic<float> g_boundDist{-1.f};              // metres to the nearest boundary edge; -1 = unknown
static bool g_floorIsStage = false;
static std::atomic<int> g_reset{0}, g_nudge{0}, g_kick{0}, g_floorfix{0};
static std::atomic<float> g_nudgeV[3], g_kickV[3];

// ── originals ───────────────────────────────────────────────────────────────
typedef int (*HookFn)(void* func, void* replace, void** backup);
static HookFn g_hook = nullptr;

static XrResult (*o_GetInstanceProcAddr)(XrHandle, const char*, XrVoidFn*);
static XrResult (*o_CreateSession)(XrHandle, const void*, XrHandle*);
static XrResult (*o_CreateReferenceSpace)(XrHandle, const RefSpaceCreateInfo*, XrHandle*);
static XrResult (*o_CreateActionSpace)(XrHandle, const ActionSpaceCreateInfo*, XrHandle*);
static XrResult (*o_DestroySpace)(XrHandle);
static XrResult (*o_LocateSpace)(XrHandle, XrHandle, XrTime, SpaceLocation*);
static XrResult (*o_LocateViews)(XrHandle, const ViewLocateInfo*, void*, uint32_t, uint32_t*, View*);
static XrResult (*o_WaitFrame)(XrHandle, const void*, FrameState*);
static XrResult (*o_EndFrame)(XrHandle, const FrameEndInfo*);
static XrResult (*o_SuggestBindings)(XrHandle, const ProfileSuggestedBinding*);
static XrResult (*o_AttachActionSets)(XrHandle, const AttachInfo*);
static XrResult (*o_SyncActions)(XrHandle, const SyncInfo*);
static XrResult (*o_LocateHandJoints)(XrHandle, const HandJointsLocateInfo*, HandJointLocations*);
// plain calls into the loader (never hooked)
static XrResult (*x_StringToPath)(XrHandle, const char*, XrPath*);
static XrResult (*x_PathToString)(XrHandle, XrPath, uint32_t, uint32_t*, char*);
static XrResult (*x_CreateActionSet)(XrHandle, const ActionSetCreateInfo*, XrHandle*);
static XrResult (*x_CreateAction)(XrHandle, const ActionCreateInfo*, XrHandle*);
static XrResult (*x_GetActionStateFloat)(XrHandle, const ActionStateGetInfo*, ActionStateFloat*);
static XrResult (*x_GetActionStateBoolean)(XrHandle, const ActionStateGetInfo*, ActionStateBoolean*);
static XrResult (*x_GetBoundsRect)(XrHandle, int32_t, float*);     // xrGetReferenceSpaceBoundsRect -> {width, depth}

// ── space registry: which XrSpace handles are play-space references ───────────────
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static XrHandle g_refSpaces[256]; static int g_nRef = 0;
static void ref_add(XrHandle s) { pthread_mutex_lock(&g_mu); if (g_nRef < 256) g_refSpaces[g_nRef++] = s; pthread_mutex_unlock(&g_mu); }
static void ref_del(XrHandle s) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_nRef; ++i) if (g_refSpaces[i] == s) { g_refSpaces[i] = g_refSpaces[--g_nRef]; break; }
    pthread_mutex_unlock(&g_mu);
}
static bool is_ref(XrHandle s) {
    bool r = false; pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_nRef; ++i) if (g_refSpaces[i] == s) { r = true; break; }
    pthread_mutex_unlock(&g_mu); return r;
}

// ── transform latched for the current frame ─────────────────────────────────────
static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static Xf g_T = { 0.f, { 0.f, 0.f, 0.f } };
static Xf cur() { pthread_mutex_lock(&g_tmu); Xf t = g_T; pthread_mutex_unlock(&g_tmu); return t; }

// ── our input: one action set added next to the app's ──────────────────────────
static XrHandle g_instance = 0, g_session = 0;
static XrHandle g_set = 0, a_trigger = 0, a_grip = 0, a_lower = 0, a_upper = 0, a_stick = 0, a_pose = 0;
static XrPath p_hand[2] = { 0, 0 };
static XrHandle g_gripSpace[2] = { 0, 0 }, g_local = 0, g_view = 0, g_floor = 0;   // ours, in the runtime's real space
static char g_note[120] = "";
static bool g_attached = false;
static std::atomic<int> g_frames{0}, g_inputs{0}, g_viaProcAddr{0};
static std::atomic<float> g_statDist{0.f}, g_statTurn{0.f}, g_statSpeed[2];   // statistics, see step()
static std::atomic<int> g_statReset{0};
static std::atomic<float> g_headY{0.f};                       // head above the real floor (m)
static std::atomic<long long> g_headAt{0};                    // CLOCK_MONOTONIC ms of that measurement

static XrPath path(const char* s) { XrPath p = 0; if (x_StringToPath && g_instance) x_StringToPath(g_instance, s, &p); return p; }

static XrHandle make_action(const char* name, int32_t type) {
    ActionCreateInfo ci; memset(&ci, 0, sizeof ci);
    ci.type = T_ACTION_CREATE_INFO; ci.actionType = type; ci.countSubactionPaths = 2; ci.subactionPaths = p_hand;
    snprintf(ci.name, sizeof ci.name, "%s", name); snprintf(ci.localized, sizeof ci.localized, "Space tools %s", name);
    XrHandle a = 0; XrResult r = x_CreateAction(g_set, &ci, &a);
    if (r < 0) LOGW("xrCreateAction(%s) = %d", name, r);
    return a;
}

static bool ensure_actions(XrHandle instance) {
    if (g_set) return true;
    if (!instance || !x_CreateActionSet || !x_CreateAction || !x_StringToPath) return false;
    g_instance = instance;
    p_hand[0] = path("/user/hand/left"); p_hand[1] = path("/user/hand/right");
    ActionSetCreateInfo si; memset(&si, 0, sizeof si);
    si.type = T_ACTION_SET_CREATE_INFO; snprintf(si.name, sizeof si.name, "aio_space_tools");
    snprintf(si.localized, sizeof si.localized, "Space tools"); si.priority = 0;
    XrResult r = x_CreateActionSet(instance, &si, &g_set);
    if (r < 0 || !g_set) { LOGW("xrCreateActionSet = %d", r); g_set = 0; return false; }
    a_trigger = make_action("aio_trigger", ACT_FLOAT);   a_grip  = make_action("aio_grip", ACT_FLOAT);
    a_lower   = make_action("aio_lower", ACT_BOOLEAN);   a_upper = make_action("aio_upper", ACT_BOOLEAN);
    a_stick   = make_action("aio_stick", ACT_BOOLEAN);   a_pose  = make_action("aio_pose", ACT_POSE);
    LOGI("action set created (instance %" PRIx64 ")", instance);
    return true;
}

// ── wrappers ────────────────────────────────────────────────────────────────
// BRIGHTNESS / COLOUR GAIN (OVR Advanced Settings' video page). The compositor can scale the
// colour of a layer (XR_KHR_composition_layer_color_scale_bias), but only if the extension was
// enabled when the instance was created — so it is added to the app's own list here. If the
// runtime refuses the longer list, the app's original request is used and colour stays off.
static const char kColorExt[] = "XR_KHR_composition_layer_color_scale_bias";
static XrResult (*o_CreateInstance)(const void*, XrHandle*);
static std::atomic<int> g_colorExt{0};
static std::atomic<int> g_dumpLayers{0};
struct InstanceCreateInfo {                       // XrInstanceCreateInfo
    int32_t type; const void* next; uint64_t flags;
    char appName[128]; uint32_t appVersion; char engineName[128]; uint32_t engineVersion; uint64_t apiVersion;
    uint32_t layerCount; const char* const* layerNames;
    uint32_t extCount; const char* const* extNames;
};
static XrResult h_CreateInstance(const void* info, XrHandle* instance) {
    const InstanceCreateInfo* ci = (const InstanceCreateInfo*)info;
    if (!ci || ci->extCount > 512 || (ci->extCount && !ci->extNames)) return o_CreateInstance(info, instance);
    for (uint32_t i = 0; i < ci->extCount; ++i)
        if (ci->extNames[i] && !strcmp(ci->extNames[i], kColorExt)) { g_colorExt.store(1); return o_CreateInstance(info, instance); }
    const char** names = (const char**)malloc(sizeof(char*) * (ci->extCount + 1));
    if (!names) return o_CreateInstance(info, instance);
    for (uint32_t i = 0; i < ci->extCount; ++i) names[i] = ci->extNames[i];
    names[ci->extCount] = kColorExt;
    InstanceCreateInfo copy = *ci; copy.extNames = names; copy.extCount = ci->extCount + 1;
    XrResult r = o_CreateInstance(&copy, instance);
    free(names);
    if (r >= 0) { g_colorExt.store(1); LOGI("instance created with %s — brightness / colour gain available", kColorExt); return r; }
    LOGW("xrCreateInstance with %s = %d — creating it as the app asked; colour gain unavailable here", kColorExt, r);
    g_colorExt.store(0);
    return o_CreateInstance(info, instance);
}
static inline bool on_enabled() { return S.enabled.load() != 0.f; }
struct ColorScaleBias { int32_t type; const void* next; float scale[4]; float bias[4]; };   // XrCompositionLayerColorScaleBiasKHR
enum : int32_t { T_COLOR_SCALE_BIAS = 1000034000 };

static XrResult h_CreateSession(XrHandle instance, const void* info, XrHandle* session) {
    XrResult r = o_CreateSession(instance, info, session);
    if (r >= 0 && session && *session) {
        g_instance = instance; g_session = *session; g_attached = false;
        g_local = g_view = g_gripSpace[0] = g_gripSpace[1] = 0;
        pthread_mutex_lock(&g_mu); g_nRef = 0; pthread_mutex_unlock(&g_mu);
        ensure_actions(instance);
        RefSpaceCreateInfo ci; memset(&ci, 0, sizeof ci);
        ci.type = T_REFERENCE_SPACE_CREATE_INFO; ci.pose.q.w = 1.f;
        ci.refType = REF_LOCAL; o_CreateReferenceSpace(*session, &ci, &g_local);     // not registered: stays real
        ci.refType = REF_VIEW;  o_CreateReferenceSpace(*session, &ci, &g_view);
        g_floor = 0;                                                  // floor-level space for the floor fix
        ci.refType = REF_STAGE; if (o_CreateReferenceSpace(*session, &ci, &g_floor) < 0) g_floor = 0;
        g_floorIsStage = g_floor != 0;
        if (!g_floor) { ci.refType = 1000426000 /* LOCAL_FLOOR */; if (o_CreateReferenceSpace(*session, &ci, &g_floor) < 0) g_floor = 0; }
        LOGI("session %" PRIx64 " — space tools active in this app", *session);
    }
    return r;
}

// ── call tracing (`trace 1`): which spaces the app locates against which, for ~3 s ──────────
// kind of each space we saw created: ref type, 'A' action space, else unknown
static pthread_mutex_t g_kmu = PTHREAD_MUTEX_INITIALIZER;
static struct { XrHandle s; int kind; } g_kinds[512]; static int g_nk = 0;
static void kind_add(XrHandle s, int k) { pthread_mutex_lock(&g_kmu); if (g_nk < 512) { g_kinds[g_nk].s = s; g_kinds[g_nk++].kind = k; } pthread_mutex_unlock(&g_kmu); }
static int kind_of(XrHandle s) {
    int k = 0; pthread_mutex_lock(&g_kmu);
    for (int i = g_nk - 1; i >= 0; --i) if (g_kinds[i].s == s) { k = g_kinds[i].kind; break; }
    pthread_mutex_unlock(&g_kmu); return k;
}
static std::atomic<long long> g_traceUntil{0};
static bool tracing() {
    long long u = g_traceUntil.load(); if (!u) return false;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    if ((long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000 > u) { g_traceUntil.store(0); LOGI("trace: end"); return false; }
    return true;
}
static void trace_once(const char* what, uint64_t a, uint64_t b, int extra) {   // each distinct (what,a,b) once
    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static struct { const char* w; uint64_t a, b; } seen[256]; static int n = 0;
    pthread_mutex_lock(&mu);
    for (int i = 0; i < n; ++i) if (seen[i].w == what && seen[i].a == a && seen[i].b == b) { pthread_mutex_unlock(&mu); return; }
    if (n < 256) { seen[n].w = what; seen[n].a = a; seen[n++].b = b; }
    pthread_mutex_unlock(&mu);
    LOGI("trace: %s %" PRIx64 "(kind %d ref %d) vs %" PRIx64 "(kind %d ref %d) x=%d", what, a, kind_of(a), is_ref(a) ? 1 : 0, b, kind_of(b), is_ref(b) ? 1 : 0, extra);
}

static XrResult (*o_CreateActionSpaceW)(XrHandle, const ActionSpaceCreateInfo*, XrHandle*);
static XrResult h_CreateActionSpace(XrHandle session, const ActionSpaceCreateInfo* info, XrHandle* space) {
    XrResult r = o_CreateActionSpaceW(session, info, space);
    if (r >= 0 && space && *space) kind_add(*space, 'A');
    return r;
}

static XrResult h_CreateReferenceSpace(XrHandle session, const RefSpaceCreateInfo* info, XrHandle* space) {
    XrResult r = o_CreateReferenceSpace(session, info, space);
    if (r >= 0 && info && space && *space) kind_add(*space, info->refType > 100 ? 9 : info->refType);
    if (r >= 0 && info && space && *space && info->refType != REF_VIEW) ref_add(*space);   // LOCAL / STAGE / LOCAL_FLOOR / UNBOUNDED
    return r;
}

static XrResult h_DestroySpace(XrHandle space) { ref_del(space); return o_DestroySpace(space); }

static XrResult h_LocateSpace(XrHandle space, XrHandle base, XrTime time, SpaceLocation* loc) {
    XrResult r = o_LocateSpace(space, base, time, loc);
    if (r < 0 || !loc) return r;
    if (tracing()) trace_once("LocateSpace", space, base, loc->next ? ((const LayerHeader*)loc->next)->type : 0);
    Xf t = cur(); if (isIdentity(t)) return r;
    bool sRef = is_ref(space), bRef = is_ref(base);
    if (sRef == bRef) return r;                                   // both in the play space, or neither
    if (bRef) {
        loc->pose = apply(t, loc->pose);
        for (SpaceVelocity* v = (SpaceVelocity*)loc->next; v; v = (SpaceVelocity*)v->next)
            if (v->type == T_SPACE_VELOCITY) { v->linear = rotY(v->linear, t.yaw); v->angular = rotY(v->angular, t.yaw); break; }
    } else {
        loc->pose = applyRight(t, loc->pose);
    }
    return r;
}

static XrResult h_LocateViews(XrHandle session, const ViewLocateInfo* info, void* state, uint32_t cap, uint32_t* count, View* views) {
    XrResult r = o_LocateViews(session, info, state, cap, count, views);
    if (r < 0 || !info || !views || !count || !cap) return r;
    if (tracing()) trace_once("LocateViews", info->space, 0, (int)*count);
    Xf t = cur(); if (isIdentity(t) || !is_ref(info->space)) return r;
    uint32_t n = *count < cap ? *count : cap;
    for (uint32_t i = 0; i < n; ++i) views[i].pose = apply(t, views[i].pose);
    return r;
}

static XrResult h_LocateHandJoints(XrHandle tracker, const HandJointsLocateInfo* info, HandJointLocations* out) {
    XrResult r = o_LocateHandJoints(tracker, info, out);
    if (r < 0 || !info || !out || !out->joints) return r;
    if (tracing()) trace_once("HandJoints", info->baseSpace, 0, out->next ? ((const LayerHeader*)out->next)->type : 0);
    Xf t = cur(); if (isIdentity(t) || !is_ref(info->baseSpace)) return r;
    for (uint32_t i = 0; i < out->jointCount; ++i) out->joints[i].pose = apply(t, out->joints[i].pose);
    // XR_FB_hand_tracking_aim: the hand's pointer ray, chained to the same call and in the same base space
    struct AimState { int32_t type; void* next; uint64_t status; Pose aimPose; float pinch[4]; };
    int guard = 0;
    for (LayerHeader* n = (LayerHeader*)out->next; n && guard < 8; n = (LayerHeader*)n->next, ++guard)
        if (n->type == 1000110003) ((AimState*)n)->aimPose = apply(t, ((AimState*)n)->aimPose);
    return r;
}

// The app composes its layers with poses in ITS play space; the runtime needs them in the
// real one. Layers are const and owned by the app, so the ones that need changing are copied.
static XrResult h_EndFrame(XrHandle session, const FrameEndInfo* info) {
    Xf t = cur();
    // `dumplayers 1`: describe what this app submits in one frame (type, whether its space is one
    // of the app's play-space references, what is chained to it), to see how its UI is composed.
    if (info && info->layers && g_dumpLayers.exchange(0)) {
        LOGI("layers: %u in this frame, transform yaw=%.2f o=%.2f,%.2f,%.2f", info->layerCount, (double)t.yaw, (double)t.o.x, (double)t.o.y, (double)t.o.z);
        for (uint32_t i = 0; i < info->layerCount && i < 32; ++i) {
            const LayerHeader* l = info->layers[i]; if (!l) { LOGI("  [%u] null", i); continue; }
            char chain[96] = ""; int guard = 0; size_t k = 0;
            for (const LayerHeader* n = (const LayerHeader*)l->next; n && guard < 6 && k < sizeof chain - 14; n = (const LayerHeader*)n->next, ++guard)
                k += (size_t)snprintf(chain + k, sizeof chain - k, " %d", n->type);
            float px = 0, py = 0, pz = 0;
            if (l->type == T_LAYER_QUAD || l->type == T_LAYER_CYLINDER || l->type == T_LAYER_EQUIRECT || l->type == T_LAYER_EQUIRECT2) {
                const LayerPosed* p = (const LayerPosed*)l; px = p->pose.p.x; py = p->pose.p.y; pz = p->pose.p.z;
            }
            LOGI("  [%u] type=%d flags=%llu space=%" PRIx64 " ref=%d view=%d pos=%.2f,%.2f,%.2f next:%s", i, l->type, (unsigned long long)l->flags,
                 l->space, is_ref(l->space) ? 1 : 0, l->space == g_view ? 1 : 0, (double)px, (double)py, (double)pz, chain[0] ? chain : " -");
            if (i < 2 || l->type == T_LAYER_PROJECTION) {      // raw words of each chained struct, to spot poses / spaces inside them
                int g2 = 0;
                for (const LayerHeader* n = (const LayerHeader*)l->next; n && g2 < 8; n = (const LayerHeader*)n->next, ++g2) {
                    const uint32_t* w = (const uint32_t*)n; char b[600]; size_t k = 0;
                    for (int j = 4; j < 28 && k < sizeof b - 24; ++j) {
                        float f; memcpy(&f, &w[j], 4);
                        if (fabsf(f) > 1e-4f && fabsf(f) < 1e4f) k += (size_t)snprintf(b + k, sizeof b - k, " %d:%.3f", j, (double)f);
                        else k += (size_t)snprintf(b + k, sizeof b - k, " %d:%x", j, w[j]);
                    }
                    LOGI("     next %d:%s", n->type, b);
                }
            }
        }
    }
    bool xf = !isIdentity(t);
    float br = S.brightness.load();
    float gain[3] = { S.color_r.load() * br, S.color_g.load() * br, S.color_b.load() * br };
    bool col = on_enabled() && g_colorExt.load() && (gain[0] != 1.f || gain[1] != 1.f || gain[2] != 1.f);
    if (!info || !info->layers || !info->layerCount || (!xf && !col)) return o_EndFrame(session, info);
    enum { MAXL = 24, MAXV = 8 };
    static thread_local const LayerHeader* ptrs[MAXL];
    static thread_local LayerProjection proj[MAXL];
    static thread_local ProjectionView pviews[MAXL][MAXV];
    static thread_local LayerPosed posed[MAXL];
    static thread_local LayerCube cube[MAXL];
    static thread_local ColorScaleBias csb[MAXL];
    if (info->layerCount > MAXL) return o_EndFrame(session, info);
    for (uint32_t i = 0; i < info->layerCount; ++i) {
        const LayerHeader* l = info->layers[i]; ptrs[i] = l;
        if (!l) continue;
        // `keepquads` (home shell): flat panels are left where the app put them. Their pointer
        // hit-test happens outside the app in real coordinates, at the pose the app submitted, so
        // moving them would separate what is drawn from what is clickable. Only the world moves.
        bool flat = l->type == T_LAYER_QUAD || l->type == T_LAYER_CYLINDER;
        bool tr = xf && is_ref(l->space) && !(flat && S.keepquads.load() != 0.f), cl = col;
        if (cl) {                                                    // leave a layer the app already colour-scales alone
            int guard = 0;
            for (const LayerHeader* n = (const LayerHeader*)l->next; n && guard < 8; n = (const LayerHeader*)n->next, ++guard)
                if (n->type == T_COLOR_SCALE_BIAS) { cl = false; break; }
        }
        if (!tr && !cl) continue;
        LayerHeader* c = nullptr;                                    // our editable copy of the layer
        switch (l->type) {
        case T_LAYER_PROJECTION: {
            const LayerProjection* p = (const LayerProjection*)l;
            proj[i] = *p;
            if (tr && p->views && p->viewCount <= MAXV) {
                for (uint32_t v = 0; v < p->viewCount; ++v) { pviews[i][v] = p->views[v]; pviews[i][v].pose = applyInv(t, p->views[v].pose); }
                proj[i].views = pviews[i];
            }
            c = &proj[i].h; break; }
        case T_LAYER_QUAD: case T_LAYER_CYLINDER: case T_LAYER_EQUIRECT: case T_LAYER_EQUIRECT2: {
            size_t sz = l->type == T_LAYER_EQUIRECT || l->type == T_LAYER_EQUIRECT2 ? 120 : 112;   // sizeof the real struct
            memcpy(&posed[i], l, sz); if (tr) posed[i].pose = applyInv(t, posed[i].pose);
            c = &posed[i].h; break; }
        case T_LAYER_CUBE: {
            cube[i] = *(const LayerCube*)l; if (tr) cube[i].orientation = qmul(qyaw(-t.yaw), cube[i].orientation);
            c = &cube[i].h; break; }
        default: break;
        }
        if (!c) continue;
        if (cl) {
            csb[i] = { T_COLOR_SCALE_BIAS, c->next, { gain[0], gain[1], gain[2], 1.f }, { 0.f, 0.f, 0.f, 0.f } };
            c->next = &csb[i];
        }
        ptrs[i] = c;
    }
    FrameEndInfo copy = *info; copy.layers = ptrs;
    return o_EndFrame(session, &copy);
}

static XrResult h_SuggestBindings(XrHandle instance, const ProfileSuggestedBinding* sb) {
    if (!sb || !sb->bindings || !ensure_actions(instance) || !x_PathToString) return o_SuggestBindings(instance, sb);
    char prof[160] = { 0 }; uint32_t n = 0;
    x_PathToString(instance, sb->profile, sizeof prof, &n, prof);
    if (!strstr(prof, "touch_controller")) return o_SuggestBindings(instance, sb);      // only the Touch family has these inputs
    enum { EXTRA = 12 };
    SuggestedBinding* all = (SuggestedBinding*)malloc(sizeof(SuggestedBinding) * (sb->count + EXTRA));
    if (!all) return o_SuggestBindings(instance, sb);
    memcpy(all, sb->bindings, sizeof(SuggestedBinding) * sb->count);
    uint32_t k = sb->count;
    static const struct { XrHandle* act; const char* l; const char* r; } map[] = {
        { &a_trigger, "/user/hand/left/input/trigger/value",    "/user/hand/right/input/trigger/value" },
        { &a_grip,    "/user/hand/left/input/squeeze/value",    "/user/hand/right/input/squeeze/value" },
        { &a_lower,   "/user/hand/left/input/x/click",          "/user/hand/right/input/a/click" },
        { &a_upper,   "/user/hand/left/input/y/click",          "/user/hand/right/input/b/click" },
        { &a_stick,   "/user/hand/left/input/thumbstick/click", "/user/hand/right/input/thumbstick/click" },
        { &a_pose,    "/user/hand/left/input/grip/pose",        "/user/hand/right/input/grip/pose" },
    };
    for (const auto& m : map) {
        if (!*m.act) continue;
        all[k].action = *m.act; all[k++].binding = path(m.l);
        all[k].action = *m.act; all[k++].binding = path(m.r);
    }
    ProfileSuggestedBinding copy = *sb; copy.bindings = all; copy.count = k;
    XrResult r = o_SuggestBindings(instance, &copy);
    if (r < 0) { LOGW("suggest with our bindings on %s = %d — retrying with the app's own only", prof, r); r = o_SuggestBindings(instance, sb); }
    else LOGI("bindings added to %s", prof);
    free(all);
    return r;
}

static XrResult h_AttachActionSets(XrHandle session, const AttachInfo* info) {
    if (!info || !info->sets || !g_set) return o_AttachActionSets(session, info);
    XrHandle* all = (XrHandle*)malloc(sizeof(XrHandle) * (info->count + 1));
    if (!all) return o_AttachActionSets(session, info);
    memcpy(all, info->sets, sizeof(XrHandle) * info->count); all[info->count] = g_set;
    AttachInfo copy = *info; copy.sets = all; copy.count = info->count + 1;
    XrResult r = o_AttachActionSets(session, &copy);
    if (r < 0) { LOGW("attach with our action set = %d — attaching the app's own only", r); r = o_AttachActionSets(session, info); }
    else {
        g_attached = true;
        for (int h = 0; h < 2; ++h) {
            ActionSpaceCreateInfo ci; memset(&ci, 0, sizeof ci);
            ci.type = T_ACTION_SPACE_CREATE_INFO; ci.action = a_pose; ci.subaction = p_hand[h]; ci.pose.q.w = 1.f;
            o_CreateActionSpace(session, &ci, &g_gripSpace[h]);
        }
        LOGI("action set attached — controller inputs available");
    }
    free(all);
    return r;
}

static XrResult h_SyncActions(XrHandle session, const SyncInfo* info) {
    if (!info || !g_attached || !g_set) return o_SyncActions(session, info);
    ActiveActionSet* all = (ActiveActionSet*)malloc(sizeof(ActiveActionSet) * (info->count + 1));
    if (!all) return o_SyncActions(session, info);
    if (info->count && info->sets) memcpy(all, info->sets, sizeof(ActiveActionSet) * info->count);
    all[info->count].set = g_set; all[info->count].subaction = 0;
    SyncInfo copy = *info; copy.sets = all; copy.count = info->count + 1;
    XrResult r = o_SyncActions(session, &copy);
    free(all);
    return r;
}

// ── per-frame step ────────────────────────────────────────────────────────────
static bool pressed(int binding) {                                 // binding = hand*10 + input
    int hand = binding / 10 - 1, input = binding % 10;
    if (hand < 0 || hand > 1 || !g_attached || !g_session) return false;
    ActionStateGetInfo gi; memset(&gi, 0, sizeof gi); gi.type = T_ACTION_STATE_GET_INFO; gi.subaction = p_hand[hand];
    if (input == 1 || input == 2) {
        gi.action = input == 1 ? a_trigger : a_grip; if (!gi.action) return false;
        ActionStateFloat st; memset(&st, 0, sizeof st); st.type = T_ACTION_STATE_FLOAT;
        return x_GetActionStateFloat(g_session, &gi, &st) >= 0 && st.active && st.current > 0.7f;
    }
    gi.action = input == 3 ? a_lower : input == 4 ? a_upper : input == 5 ? a_stick : 0; if (!gi.action) return false;
    ActionStateBoolean st; memset(&st, 0, sizeof st); st.type = T_ACTION_STATE_BOOLEAN;
    return x_GetActionStateBoolean(g_session, &gi, &st) >= 0 && st.active && st.current;
}

static bool real_pose(XrHandle space, XrTime time, Pose* out, XrHandle base = 0) {
    if (!base) base = g_local;
    if (!space || !base) return false;
    SpaceLocation loc; memset(&loc, 0, sizeof loc); loc.type = T_SPACE_LOCATION;
    if (o_LocateSpace(space, base, time, &loc) < 0) return false;
    if ((loc.flags & (LOC_ORIENTATION_VALID | LOC_POSITION_VALID)) != (LOC_ORIENTATION_VALID | LOC_POSITION_VALID)) return false;
    *out = loc.pose; return true;
}

static void step(XrTime time) {
    static XrTime lastTime = 0;
    static V3 dyn = { 0.f, 0.f, 0.f }, vel = { 0.f, 0.f, 0.f };   // what drag / fling / gravity added, and its velocity
    static float dynYaw = 0.f;
    static bool prevValid[2] = { false, false }; static Pose prev[2];
    static bool wasDrag = false, prevSnapL = false, prevSnapR = false, prevToggle = false, toggled = false;
    static V3 velHist[4]; static int velN = 0;

    float dt = lastTime ? (float)((double)(time - lastTime) * 1e-9) : 0.f; lastTime = time;
    if (dt < 0.f || dt > 0.1f) dt = 0.f;
    if (g_reset.exchange(0)) { dyn = { 0, 0, 0 }; vel = { 0, 0, 0 }; dynYaw = 0.f; toggled = false; }
    // Test / scripting hooks: add a one-off displacement or velocity exactly as a drag or a
    // fling release would (in play-space axes), so momentum, gravity and friction can be
    // exercised without a controller.
    if (g_nudge.exchange(0)) { dyn = add(dyn, { g_nudgeV[0].load(), g_nudgeV[1].load(), g_nudgeV[2].load() }); }
    if (g_kick.exchange(0))  { vel = add(vel, { g_kickV[0].load(), g_kickV[1].load(), g_kickV[2].load() }); }

    bool on = S.enabled.load() != 0.f;
    // `statics` off (the home shell's default): the fixed height / offset / rotation are left out
    // and only what drag, turn and fling add is applied. The shell anchors its menus and windows
    // in its own play space, so a fixed offset there leaves every menu displaced from the person.
    bool statics = S.statics.load() != 0.f;
    float baseYaw = statics ? S.yawdeg.load() * 0.017453292f : 0.f, yaw = baseYaw + dynYaw;
    Pose hand[2]; bool hv[2];
    for (int h = 0; h < 2; ++h) hv[h] = on && real_pose(g_gripSpace[h], time, &hand[h]);
    if (hv[0] || hv[1]) g_inputs.store(1);

    // SELF-TEST (`sim` bitmask, off = 0): stand in for a person holding a controller, so the
    // input-driven paths can be checked by reading the offset back.
    //   1  the left hand moves along +X at 0.5 m/s (and yaws at 1 rad/s) instead of its real pose
    //   2  the space-drag input on the left hand is held        8  the space-turn input is held
    //   4  snap-left is held (one snap per rising edge)         16 the height-toggle input is held
    int sim = (int)S.sim.load();
    static float simT = 0.f;
    if (sim & 1) { simT += dt; hv[0] = true; hand[0].p = { 0.5f * simT, 1.f, -0.3f }; hand[0].q = qyaw(simT); }
    else simT = 0.f;

    // FLOOR FIX (OVR Advanced Settings' "fix floor"): with a controller resting on the real
    // floor, choose the height offset that puts the game's floor exactly there. Measured in the
    // runtime's own floor-level space, so it corrects whatever the Quest calibration got wrong.
    if (g_floorfix.exchange(0)) {
        float low = 1e9f; Pose p;
        for (int h = 0; h < 2; ++h) if (real_pose(g_gripSpace[h], time, &p, g_floor) && p.p.y < low) low = p.p.y;
        if (low < 1e8f) {
            float fix = 0.03f - low;                                 // the grip pose sits ~3 cm above the surface
            S.height.store(fix);
            snprintf(g_note, sizeof g_note, "floor fix: controller at %.3f m -> height offset %.3f", (double)low, (double)fix);
        } else snprintf(g_note, sizeof g_note, "floor fix: no tracked controller / no floor-level space in this app");
        LOGI("%s", g_note);
    }

    // space drag: the world follows the hand, so the offset moves the opposite way
    int dragBind[2] = { (int)S.drag_a.load(), (int)S.drag_b.load() };
    if (sim & 2) dragBind[0] = 11;
    bool dragging = false; V3 frameVel = { 0, 0, 0 };
    for (int b : dragBind) {
        int h = b / 10 - 1; if (h < 0 || h > 1 || !hv[h] || !(pressed(b) || ((sim & 2) && h == 0))) continue;
        if (prevValid[h]) {
            V3 d = mul(rotY(sub(hand[h].p, prev[h].p), yaw), -S.drag_scale.load());
            dyn = add(dyn, d); if (dt > 0.f) frameVel = mul(d, 1.f / dt);
        }
        dragging = true; break;
    }
    if (dragging) { velHist[velN++ & 3] = frameVel; vel = { 0, 0, 0 }; }
    else if (wasDrag && S.fling.load() != 0.f) {                    // released: keep the average of the last frames
        V3 a = { 0, 0, 0 }; int n = velN < 4 ? velN : 4;
        for (int i = 0; i < n; ++i) a = add(a, velHist[i]);
        if (n) vel = mul(a, S.fling_strength.load() / (float)n);
    }
    if (!dragging) velN = 0;
    wasDrag = dragging;

    // space turn: the world rotates with the hand's heading, pivoting on the hand
    int turnBind[2] = { (int)S.turn_a.load(), (int)S.turn_b.load() };
    if (sim & 8) turnBind[0] = 11;
    for (int b : turnBind) {
        int h = b / 10 - 1; if (h < 0 || h > 1 || !hv[h] || !prevValid[h] || !(pressed(b) || ((sim & 8) && h == 0))) continue;
        float d = heading(hand[h].q) - heading(prev[h].q);
        if (d > 3.14159265f) d -= 6.2831853f; if (d < -3.14159265f) d += 6.2831853f;
        float ny = yaw - d;
        dyn = add(dyn, sub(rotY(hand[h].p, yaw), rotY(hand[h].p, ny)));
        dynYaw -= d; yaw = ny; break;
    }

    // snap turn: fixed angle on the press edge, pivoting on the head
    bool sl = pressed((int)S.snap_left.load()) || (sim & 4), sr = pressed((int)S.snap_right.load());
    if ((sl && !prevSnapL) || (sr && !prevSnapR)) {
        float a = S.snap_angle.load() * 0.017453292f * ((sl && !prevSnapL) ? 1.f : -1.f);
        Pose head; V3 c = { 0, 0, 0 }; if (real_pose(g_view, time, &head)) c = head.p;
        float ny = yaw + a;
        dyn = add(dyn, sub(rotY(c, yaw), rotY(c, ny)));
        dynYaw += a; yaw = ny;
    }
    prevSnapL = sl; prevSnapR = sr;

    // height toggle
    bool tg = pressed((int)S.htoggle.load()) || (sim & 16);
    if (tg && !prevToggle) toggled = !toggled;
    prevToggle = tg;

    // momentum, gravity, friction
    if (!dragging && dt > 0.f) {
        if (S.gravity.load() != 0.f && (dyn.y > 0.f || vel.y > 0.f)) vel.y -= S.gravity_strength.load() * dt;
        dyn = add(dyn, mul(vel, dt));
        if (S.gravity.load() != 0.f && dyn.y <= 0.f) {             // landed: back on the configured floor height
            dyn.y = 0.f; if (vel.y < 0.f) vel.y = 0.f;
            vel.x *= 0.f; vel.z *= 0.f;                              // no sliding once on the ground
        }
        float f = S.friction.load();
        if (f > 0.f) { float k = 1.f - f * dt; if (k < 0.f) k = 0.f; vel = mul(vel, k); }
    }
    // STATISTICS (OVR Advanced Settings' page): real movement in the room, before any offset —
    // distance the head travelled on the floor plane, how far it turned, fastest hand speed.
    {
        // LIVE HEIGHT for the panel: the head above the real floor, and when it was measured.
        {
            Pose fp;
            if (g_floor && real_pose(g_view, time, &fp, g_floor)) {
                struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
                g_headY.store(fp.p.y); g_headAt.store((long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
            }
        }
        static Pose ph; static bool pv = false; Pose hp;
        if (g_statReset.exchange(0)) { g_statDist.store(0.f); g_statTurn.store(0.f); g_statSpeed[0].store(0.f); g_statSpeed[1].store(0.f); }
        if (real_pose(g_view, time, &hp)) {
            if (pv) {
                float dx = hp.p.x - ph.p.x, dz = hp.p.z - ph.p.z, m = sqrtf(dx * dx + dz * dz);
                if (m < 0.5f) g_statDist.store(g_statDist.load() + m);          // a larger step is a tracking jump
                float r = heading(hp.q) - heading(ph.q);
                if (r > 3.14159265f) r -= 6.2831853f; if (r < -3.14159265f) r += 6.2831853f;
                g_statTurn.store(g_statTurn.load() + r);
            }
            ph = hp; pv = true;
        } else pv = false;
        for (int h = 0; h < 2; ++h) {
            if (!hv[h] || !prevValid[h] || dt <= 0.f) continue;
            V3 d = sub(hand[h].p, prev[h].p);
            float s = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z) / dt;
            if (s < 50.f && s > g_statSpeed[h].load()) g_statSpeed[h].store(s);
        }
    }
    // PUSH-TO-TALK and CHAPERONE PROXIMITY WARNING: only the state is worked out here; muting
    // the microphone and sounding the warning are done by the Java side, which polls g_poll.
    //   sim 32 = push-to-talk held, sim 64 = pretend the head is at the boundary
    {
        int pb = (int)S.ptt.load(), bits = 0;
        if (pb || (sim & 32)) { bits |= 1; if ((pb && pressed(pb)) || (sim & 32)) bits |= 2; }
        static float ext[2] = { 0.f, 0.f }; static int age = 0;
        float warn = S.bound_warn.load(), dist = -1.f;
        if (warn > 0.f && g_floorIsStage && x_GetBoundsRect) {
            if (age-- <= 0) {
                age = 120; float e[2] = { 0.f, 0.f };
                XrResult br = x_GetBoundsRect(g_session, REF_STAGE, e);
                if (br == 0) { ext[0] = e[0]; ext[1] = e[1]; } else ext[0] = ext[1] = 0.f;
                static int lastBr = 12345;                                 // log each distinct answer once
                if (br != lastBr) { lastBr = br; LOGI("boundary: xrGetReferenceSpaceBoundsRect = %d, %.2f x %.2f m", br, (double)e[0], (double)e[1]); }
            }
            Pose hp;
            if (ext[0] > 0.f && ext[1] > 0.f && real_pose(g_view, time, &hp, g_floor)) {
                float dx = ext[0] * 0.5f - fabsf(hp.p.x), dz = ext[1] * 0.5f - fabsf(hp.p.z);
                dist = dx < dz ? dx : dz;
            }
        } else age = 0;
        g_boundDist.store(dist);
        if ((sim & 64) || (warn > 0.f && dist > -0.5f && dist < warn)) bits |= 4;
        g_poll.store(bits);
    }
    for (int h = 0; h < 2; ++h) { prevValid[h] = hv[h]; if (hv[h]) prev[h] = hand[h]; }

    Xf t = { 0.f, { 0.f, 0.f, 0.f } };
    // `noxf` (set in the home shell): never move this app's play space. The shell's pointer
    // hit-test for its menus and windows does not go through the poses we transform, so any
    // offset there leaves the panels drawn in one place and clickable in another. Live height,
    // statistics, push-to-talk and the boundary warning still run.
    if (on && S.noxf.load() == 0.f) {
        t.yaw = yaw;
        V3 fixed = { 0.f, 0.f, 0.f };
        if (statics) fixed = { S.offx.load(), S.height.load() + (toggled ? S.htoggle_offset.load() : 0.f), S.offz.load() };
        t.o = add(fixed, dyn);
    }
    pthread_mutex_lock(&g_tmu); g_T = t; pthread_mutex_unlock(&g_tmu);
}

static XrResult h_WaitFrame(XrHandle session, const void* info, FrameState* state) {
    XrResult r = o_WaitFrame(session, info, state);
    if (r >= 0 && state && session == g_session) { g_frames.fetch_add(1); step(state->predictedDisplayTime); }
    return r;
}

// Apps reach OpenXR two ways. Native code linked against the loader calls its exported
// functions (VrShell does) — those are inline-hooked. Engines (Unity, Unreal) instead ask
// xrGetInstanceProcAddr for each function, and with no API layer active the loader answers
// with the RUNTIME's own function pointers, so the exports are never called. For that path
// the pointer handed out is replaced by the same wrapper, and the runtime's pointer becomes
// that wrapper's "original" (calling the runtime directly is what the export would have done).
static void wrap_lookup(const char* name, XrVoidFn* fn);
// Some clients (Meta's OVRPlugin under Unreal) first ask for "xrGetInstanceProcAddr" ITSELF and
// then resolve everything through the pointer they got back — the runtime's own lookup, which
// no export hook sees. So the lookup function is wrapped too.
static XrResult (*o_RuntimeProcAddr)(XrHandle, const char*, XrVoidFn*);
static XrResult h_RuntimeProcAddr(XrHandle instance, const char* name, XrVoidFn* fn) {
    XrResult r = o_RuntimeProcAddr(instance, name, fn);
    if (r >= 0 && fn && *fn && name) wrap_lookup(name, fn);
    return r;
}
static XrResult h_GetInstanceProcAddr(XrHandle instance, const char* name, XrVoidFn* fn) {
    XrResult r = o_GetInstanceProcAddr(instance, name, fn);
    if (r >= 0 && fn && *fn && name) wrap_lookup(name, fn);
    return r;
}
static void wrap_lookup(const char* name, XrVoidFn* fn) {
    {   // every distinct function the app asks for, once (to find pose paths we do not cover)
        static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; static char seen[300][64]; static int n = 0;
        pthread_mutex_lock(&mu); bool dup = false;
        for (int i = 0; i < n; ++i) if (!strncmp(seen[i], name, 63)) { dup = true; break; }
        if (!dup && n < 300) { snprintf(seen[n++], 64, "%s", name); LOGI("lookup: %s", name); }
        pthread_mutex_unlock(&mu);
    }
    if (!strcmp(name, "xrCreateActionSpace") && *fn != (XrVoidFn)h_CreateActionSpace) {
        o_CreateActionSpaceW = (XrResult(*)(XrHandle, const ActionSpaceCreateInfo*, XrHandle*))*fn;
        o_CreateActionSpace = o_CreateActionSpaceW;
        *fn = (XrVoidFn)h_CreateActionSpace;
        return;
    }
    if (!strcmp(name, "xrGetInstanceProcAddr")) {
        if (*fn != (XrVoidFn)h_RuntimeProcAddr && *fn != (XrVoidFn)h_GetInstanceProcAddr) {
            o_RuntimeProcAddr = (XrResult(*)(XrHandle, const char*, XrVoidFn*))*fn;
            *fn = (XrVoidFn)h_RuntimeProcAddr;
        }
        return;
    }
    static const struct { const char* name; XrVoidFn wrap; XrVoidFn* orig; } tbl[] = {
        { "xrCreateSession", (XrVoidFn)h_CreateSession, (XrVoidFn*)&o_CreateSession },
        { "xrCreateReferenceSpace", (XrVoidFn)h_CreateReferenceSpace, (XrVoidFn*)&o_CreateReferenceSpace },
        { "xrDestroySpace", (XrVoidFn)h_DestroySpace, (XrVoidFn*)&o_DestroySpace },
        { "xrLocateSpace", (XrVoidFn)h_LocateSpace, (XrVoidFn*)&o_LocateSpace },
        { "xrLocateViews", (XrVoidFn)h_LocateViews, (XrVoidFn*)&o_LocateViews },
        { "xrWaitFrame", (XrVoidFn)h_WaitFrame, (XrVoidFn*)&o_WaitFrame },
        { "xrEndFrame", (XrVoidFn)h_EndFrame, (XrVoidFn*)&o_EndFrame },
        { "xrSuggestInteractionProfileBindings", (XrVoidFn)h_SuggestBindings, (XrVoidFn*)&o_SuggestBindings },
        { "xrAttachSessionActionSets", (XrVoidFn)h_AttachActionSets, (XrVoidFn*)&o_AttachActionSets },
        { "xrSyncActions", (XrVoidFn)h_SyncActions, (XrVoidFn*)&o_SyncActions },
        { "xrLocateHandJointsEXT", (XrVoidFn)h_LocateHandJoints, (XrVoidFn*)&o_LocateHandJoints },   // extension: only reachable this way
    };
    for (const auto& e : tbl) {
        if (strcmp(name, e.name) != 0) continue;
        if (*fn != e.wrap) { *e.orig = *fn; *fn = e.wrap; g_viaProcAddr.store(1); }
        break;
    }
    // functions we call ourselves: prefer the runtime's own entry too
    if (!strcmp(name, "xrCreateActionSpace")) o_CreateActionSpace = (XrResult(*)(XrHandle, const ActionSpaceCreateInfo*, XrHandle*))*fn;
}

// ── installation ────────────────────────────────────────────────────────────
static std::atomic<int> g_hooked{0};
static char g_status[160] = "waiting for an OpenXR loader";

// ── a loaded module's exported symbols, from its own DT_GNU_HASH / DT_HASH ─────────────
struct Module {
    uintptr_t base; const ElfW(Dyn)* dyn;
    const ElfW(Sym)* sym; const char* str;
    const uint32_t* gnu; const uint32_t* sysv;
};
static bool module_init(Module* m) {
    for (const ElfW(Dyn)* d = m->dyn; d->d_tag != DT_NULL; ++d) {
        uintptr_t p = m->base + d->d_un.d_ptr;                       // bionic leaves these unrelocated
        if (d->d_tag == DT_SYMTAB) m->sym = (const ElfW(Sym)*)p;
        else if (d->d_tag == DT_STRTAB) m->str = (const char*)p;
        else if (d->d_tag == DT_GNU_HASH) m->gnu = (const uint32_t*)p;
        else if (d->d_tag == DT_HASH) m->sysv = (const uint32_t*)p;
    }
    return m->sym && m->str && (m->gnu || m->sysv);
}
static void* module_sym(const Module* m, const char* name) {
    if (m->gnu) {
        uint32_t nb = m->gnu[0], symoff = m->gnu[1], bloomN = m->gnu[2];
        const uint32_t* buckets = m->gnu + 4 + bloomN * 2;             // 64-bit bloom words
        const uint32_t* chain = buckets + nb;
        uint32_t h = 5381; for (const uint8_t* c = (const uint8_t*)name; *c; ++c) h = h * 33 + *c;
        uint32_t i = nb ? buckets[h % nb] : 0;
        if (i >= symoff) for (;; ++i) {
            uint32_t ch = chain[i - symoff];
            if ((ch | 1) == (h | 1) && !strcmp(m->str + m->sym[i].st_name, name))
                return m->sym[i].st_shndx ? (void*)(m->base + m->sym[i].st_value) : nullptr;
            if (ch & 1) break;
        }
        return nullptr;
    }
    uint32_t nb = m->sysv[0]; const uint32_t* buckets = m->sysv + 2; const uint32_t* chain = buckets + nb;
    uint32_t h = 0; for (const uint8_t* c = (const uint8_t*)name; *c; ++c) { h = (h << 4) + *c; uint32_t g = h & 0xF0000000u; h ^= g >> 24; h &= ~g; }
    for (uint32_t i = nb ? buckets[h % nb] : 0; i; i = chain[i])
        if (!strcmp(m->str + m->sym[i].st_name, name)) return m->sym[i].st_shndx ? (void*)(m->base + m->sym[i].st_value) : nullptr;
    return nullptr;
}
template <class F> static void plain(const Module* m, const char* sym, F* out) { *out = (F)module_sym(m, sym); }

} // namespace

// Every wrapper keeps the original's signature and is installed with the framework's own
// inline-hook function on the loader's exported entry point. xrCreateActionSpace is only
// called by us (for our grip-pose spaces), so it is looked up, not hooked.
static void install_all(const Module* handle) {
    int ok = 0, want = 0;
    struct H { const char* sym; void* repl; void** orig; };
    H hooks[] = {
        { "xrGetInstanceProcAddr", (void*)h_GetInstanceProcAddr, (void**)&o_GetInstanceProcAddr },
        { "xrCreateInstance", (void*)h_CreateInstance, (void**)&o_CreateInstance },
        { "xrCreateSession", (void*)h_CreateSession, (void**)&o_CreateSession },
        { "xrCreateReferenceSpace", (void*)h_CreateReferenceSpace, (void**)&o_CreateReferenceSpace },
        { "xrDestroySpace", (void*)h_DestroySpace, (void**)&o_DestroySpace },
        { "xrLocateSpace", (void*)h_LocateSpace, (void**)&o_LocateSpace },
        { "xrLocateViews", (void*)h_LocateViews, (void**)&o_LocateViews },
        { "xrWaitFrame", (void*)h_WaitFrame, (void**)&o_WaitFrame },
        { "xrEndFrame", (void*)h_EndFrame, (void**)&o_EndFrame },
        { "xrSuggestInteractionProfileBindings", (void*)h_SuggestBindings, (void**)&o_SuggestBindings },
        { "xrAttachSessionActionSets", (void*)h_AttachActionSets, (void**)&o_AttachActionSets },
        { "xrSyncActions", (void*)h_SyncActions, (void**)&o_SyncActions },
    };
    for (H& h : hooks) {
        ++want;
        void* f = module_sym(handle, h.sym);
        if (!f) { LOGW("%s not exported by the loader", h.sym); continue; }
        // Some exports are a single `B target` in front of the real function (in VrShell's loader
        // xrGetInstanceProcAddr is `b .+4`). An inline hook needs more than 4 bytes, so patching
        // the stub also overwrote the head of the function it jumps to — and the relocated stub
        // then jumped straight into the overwritten bytes (crashed ShellClayAppInit). Follow
        // the jump and hook the real entry instead.
        for (int hop = 0; hop < 4; ++hop) {
            uint32_t w = *(const uint32_t*)f;
            if ((w & 0xFC000000u) != 0x14000000u) break;
            int64_t imm = (int64_t)(w & 0x03FFFFFFu); if (imm & 0x02000000) imm -= 0x04000000;
            f = (uint8_t*)f + imm * 4;
        }
        if (g_hook(f, h.repl, h.orig) != 0 || !*h.orig) { LOGW("hook(%s) failed", h.sym); continue; }
        ++ok;
    }
    o_CreateActionSpace = (XrResult(*)(XrHandle, const ActionSpaceCreateInfo*, XrHandle*))module_sym(handle, "xrCreateActionSpace");
    snprintf(g_status, sizeof g_status, "OpenXR loader hooked (%d/%d entry points)", ok, want);
    LOGI("%s", g_status);
}

// ── LSPosed / Vector native API ─────────────────────────────────────────────────
// The framework calls native_init() in libraries listed in the module's assets/native_init
// right after loading them, hands over its inline-hook function, and then calls the returned
// callback for every library the process loads afterwards.
struct NativeAPIEntries { uint32_t version; HookFn hook_func; int (*unhook_func)(void*); };
typedef void (*NativeOnModuleLoaded)(const char* name, void* handle);

static std::atomic<int> g_xr_wanted{0};       // set by Entry for processes that should get the space tools

// The loader is not always loaded on its own: a native app (VrShell's libshell, for one) links
// it as a dependency, and the framework's callback only names the top-level library. So on
// every load event the process's module list is searched for libopenxr_loader.so, and its
// exports are resolved from its own dynamic symbol table (a dlopen by path from this
// library's linker namespace is not guaranteed to be allowed).
static int find_loader_cb(struct dl_phdr_info* i, size_t, void* out) {
    const char* n = i->dlpi_name; if (!n) return 0;
    const char* b = strrchr(n, '/'); b = b ? b + 1 : n;
    if (strcmp(b, "libopenxr_loader.so") != 0) return 0;
    Module* m = (Module*)out; m->base = i->dlpi_addr;
    for (int k = 0; k < i->dlpi_phnum; ++k)
        if (i->dlpi_phdr[k].p_type == PT_DYNAMIC) m->dyn = (const ElfW(Dyn)*)(i->dlpi_addr + i->dlpi_phdr[k].p_vaddr);
    return m->dyn ? 1 : 0;
}
static void xr_on_library(const char* name, void*) {
    if (!g_xr_wanted.load() || !g_hook || g_hooked.load()) return;
    Module m; memset(&m, 0, sizeof m);
    dl_iterate_phdr(find_loader_cb, &m);
    if (!m.dyn || !module_init(&m)) return;
    if (g_hooked.exchange(1)) return;
    LOGI("libopenxr_loader.so found (seen while loading %s)", name ? name : "?");
    plain(&m, "xrStringToPath", &x_StringToPath);               plain(&m, "xrPathToString", &x_PathToString);
    plain(&m, "xrCreateActionSet", &x_CreateActionSet);         plain(&m, "xrCreateAction", &x_CreateAction);
    plain(&m, "xrGetActionStateFloat", &x_GetActionStateFloat); plain(&m, "xrGetActionStateBoolean", &x_GetActionStateBoolean);
    plain(&m, "xrGetReferenceSpaceBoundsRect", &x_GetBoundsRect);
    install_all(&m);
}
// Entry calls this after opting the process in, in case the loader was already mapped.
extern "C" void xr_scan() { xr_on_library("startup scan", nullptr); }

extern "C" __attribute__((visibility("default")))
NativeOnModuleLoaded native_init(const NativeAPIEntries* entries) {
    g_hook = entries ? entries->hook_func : nullptr;
    LOGI("native_init: framework hook API %s", g_hook ? "available" : "MISSING");
    return xr_on_library;
}

// ── control surface (JNI in core/vector_entry.cpp) ────────────────────────────────
extern "C" void xr_enable() { g_xr_wanted.store(1); }

extern "C" int xr_set(const char* name, float v) {
    if (!name) return 0;
    static const struct { const char* n; std::atomic<float>* p; } map[] = {
        { "enabled", &S.enabled }, { "offx", &S.offx }, { "height", &S.height }, { "offz", &S.offz }, { "yaw", &S.yawdeg },
        { "drag_a", &S.drag_a }, { "drag_b", &S.drag_b }, { "turn_a", &S.turn_a }, { "turn_b", &S.turn_b },
        { "snap_left", &S.snap_left }, { "snap_right", &S.snap_right }, { "snap_angle", &S.snap_angle },
        { "fling", &S.fling }, { "fling_strength", &S.fling_strength }, { "friction", &S.friction },
        { "gravity", &S.gravity }, { "gravity_strength", &S.gravity_strength },
        { "htoggle", &S.htoggle }, { "htoggle_offset", &S.htoggle_offset }, { "drag_scale", &S.drag_scale },
        { "sim", &S.sim }, { "ptt", &S.ptt }, { "bound_warn", &S.bound_warn }, { "statics", &S.statics }, { "noxf", &S.noxf }, { "keepquads", &S.keepquads },
        { "brightness", &S.brightness }, { "color_r", &S.color_r }, { "color_g", &S.color_g }, { "color_b", &S.color_b },
    };
    if (!strcmp(name, "reset")) { g_reset.store(1); return 1; }
    if (!strcmp(name, "floorfix")) { g_floorfix.store(1); return 1; }   // put a controller on the floor first
    if (!strcmp(name, "statreset")) { g_statReset.store(1); return 1; }
    if (!strcmp(name, "dumplayers")) { g_dumpLayers.store(1); return 1; }
    if (!strcmp(name, "trace")) {
        struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
        g_traceUntil.store((long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000 + (long long)(v > 0 ? v * 1000 : 3000));
        LOGI("trace: start"); return 1;
    }
    static const char* axes[] = { "x", "y", "z" };
    for (int i = 0; i < 3; ++i) {
        char n[16];
        snprintf(n, sizeof n, "nudge%s", axes[i]); if (!strcmp(name, n)) { for (auto& a : g_nudgeV) a.store(0.f); g_nudgeV[i].store(v); g_nudge.store(1); return 1; }
        snprintf(n, sizeof n, "kick%s", axes[i]);  if (!strcmp(name, n)) { for (auto& a : g_kickV) a.store(0.f);  g_kickV[i].store(v);  g_kick.store(1);  return 1; }
    }
    for (const auto& m : map) if (!strcmp(name, m.n)) { m.p->store(v); return 1; }
    return 0;
}

// The head's height above the real floor and the vertical offset this process applies on top,
// or 0 when this process has not measured it within the last second (not drawing frames).
extern "C" int xr_live(float* head, float* offset) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    long long now = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000, at = g_headAt.load();
    if (!g_session || !at || now - at > 1000) return 0;
    *head = g_headY.load(); *offset = cur().o.y;
    return 1;
}

extern "C" int xr_poll() { return g_session ? g_poll.load() : 0; }

extern "C" int xr_status(char* out, int cap) {
    Xf t = cur();
    return snprintf(out, (size_t)cap, "%s; hookapi=%d path=%s session=%d inputs=%d frames=%d offset=%.2f,%.2f,%.2f yaw=%.1f moved=%.1fm turned=%.1f hands=%.1f/%.1fm/s boundary=%.2fm poll=%d colour=%d%s%s",
                    g_status, g_hook ? 1 : 0, g_viaProcAddr.load() ? "procaddr" : "exports", g_session ? 1 : 0, g_inputs.load(), g_frames.load(),
                    (double)t.o.x, (double)t.o.y, (double)t.o.z, (double)(t.yaw * 57.29578f),
                    (double)g_statDist.load(), (double)(fabsf(g_statTurn.load()) / 6.2831853f),
                    (double)g_statSpeed[0].load(), (double)g_statSpeed[1].load(),
                    (double)g_boundDist.load(), g_poll.load(), g_colorExt.load(),
                    g_note[0] ? "; " : "", g_note);
}
