/* AAPlugin.cpp — Android Auto HMI RA Plugin for BMW NBT EVO (ID5/ID6, QNX 6.5.0 / ARMv7).
 *
 * Ported from bmw-cic-mmi/aa/src/plugin/AAPlugin.cpp to the NBT EVO PluginApp ABI
 * documented by nbt-evo-toolkit/capabilities/plugins/:
 *   - Strictly single-threaded on the HMI UI dispatcher thread (ZERO pthread_create,
 *     ZERO blocking I/O inside HmiMain3D!).
 *   - All USB/TCP/TLS/AA/video/audio work runs in the isolated `nbtevo_aa` child
 *     process launched with posix_spawn() (stdio redirected to /dev/null).
 *   - A self-rescheduling bmw::Runnable polls waitpid(WNOHANG) and the lock-free
 *     /nbtevo_aa_ctl SHM block every 250 ms on the UI thread, updating RHMI models
 *     and button SELECTABLE properties safely.
 *   - ZERO `%` or `/` operators on integers (GCC 4.4.2 ARM would emit __umodsi3/
 *     __udivsi3, which NBT EVO's libc.so.3 does not export!).
 *   - Handles NBT EVO state focus (event 1, key 4) and visibility (event 11, key 23)
 *     so leaving AA (MENU/BACK/PDC) hides the Screen/ILM layer while keeping AA alive.
 *   - Supports optional RHMI key events (if AAPlugin_terminalui.xml is used) and
 *     optional vehicle.location / mmi.language via dlsym() so missing symbols never
 *     break dlopen(RTLD_NOW).
 */
#include "nbtevo_sdk.h"
#include "evo_paths.h"
#include "evo_ipc.h"
#include "aa_i18n.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <fcntl.h>
#include <unistd.h>
#include <spawn.h>
#include <signal.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/mman.h>

extern char** environ;

/* Globally unique IDs matching AAPlugin.xml (and AAPlugin_terminalui.xml) */
enum {
    /* Components (setProperty targets) */
    COMP_ENTRY       = 1,
    COMP_BTN_CONNECT = 11,
    COMP_BTN_DISCONN = 12,
    COMP_BTN_SCREEN  = 13,
    COMP_BTN_AUDIO   = 14,
    COMP_BTN_LOGS    = 15,
    COMP_BTN_AUTO    = 16,
    COMP_LBL_STATUS  = 17,
    COMP_LIST_DETAIL = 18,
    COMP_OPT_SHOW    = 19,
    COMP_OPT_TOUCH   = 20,

    /* Actions */
    ACT_ENTRY_OPEN   = 30, /* hmiAction -> STATE_MAIN */
    ACT_OPEN_ACTIVE  = 31, /* hmiAction -> STATE_AA_ACTIVE */
    ACT_CONNECT      = 40, /* raAction */
    ACT_DISCONNECT   = 41, /* raAction */
    ACT_SCREEN_MODE  = 42, /* raAction */
    ACT_AUDIO_MODE   = 43, /* raAction */
    ACT_LOGGING      = 44, /* raAction */
    ACT_AUTOCONNECT  = 45, /* raAction */
    ACT_OPT_SHOW     = 46, /* raAction (OPTION menu: Show AA) */
    ACT_OPT_TOUCH    = 47, /* raAction (OPTION menu: Toggle Touch) */
    ACT_AA_KEYS      = 48, /* raAction (optional terminalUI key input) */

    /* Models */
    MDL_STATUS_LINE  = 60, /* raDataModel: single-line status */
    MDL_DETAIL_TEXT  = 61, /* raListModel modelType="Richtext": multi-line config + telemetry */
    MDL_LOCATION     = 62, /* optional raDataRequestModel vehicle.location */
    MDL_LANGUAGE     = 63, /* optional raDataRequestModel mmi.language */

    /* Events */
    EVT_FOCUS_AA     = 80, /* focusEvent -> STATE_AA_ACTIVE */
    EVT_FOCUS_MAIN   = 81, /* focusEvent -> STATE_MAIN */

    /* States */
    STATE_MAIN       = 100,
    STATE_AA_ACTIVE  = 110,

    /* Property IDs (carve-verified in 03-descfile-xml-reference.md §7.3) */
    PROP_SELECTABLE  = 2,

    /* State event IDs (on-car verified in 06-runtime-api-reference.md §A.2) */
    HMI_EVT_FOCUS      = 1,  /* map key 4:  bool focused */
    HMI_EVT_VISIBILITY = 11  /* map key 23: bool visible */
};

static const char* kModeNames[EVO_SCREEN_MODE_COUNT] = {
    "1280x480 CID",
    "1440x540 CID",
    "800x480 Split",
    "800x480 Compat"
};

static const char* data_dir_path(void) {
    const char* env = getenv("NBTEVO_AA_DIR");
    return (env && env[0]) ? env : EVO_DATA_DIR;
}

static const char* daemon_bin_path(void) {
    const char* env = getenv("NBTEVO_AA_DAEMON");
    return (env && env[0]) ? env : EVO_DAEMON_BIN;
}

static void make_path(char* out, size_t cap, const char* dir, const char* file) {
    snprintf(out, cap, "%s/%s", dir, file);
}

static bool file_exists_in(const char* dir, const char* file) {
    char p[256];
    make_path(p, sizeof p, dir, file);
    return access(p, F_OK) == 0;
}

static void touch_file(const char* dir, const char* file) {
    char p[256];
    mkdir(dir, 0755);
    make_path(p, sizeof p, dir, file);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) close(fd);
}

static void remove_file(const char* dir, const char* file) {
    char p[256];
    make_path(p, sizeof p, dir, file);
    unlink(p);
}

static void write_text_file(const char* dir, const char* file, const char* text) {
    char p[256];
    mkdir(dir, 0755);
    make_path(p, sizeof p, dir, file);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        ssize_t w = write(fd, text, strlen(text));
        (void)w;
        close(fd);
    }
}

static void plugin_marker(const char* path, const char* what) {
    FILE* f = fopen(path, "w");
    if (f) {
        fprintf(f, "%s pid=%d time=%ld\n", what, (int)getpid(), (long)time(0));
        fclose(f);
    }
}

static void plog(bool enabled, const char* msg) {
    if (!enabled || !msg) return;
    mkdir(EVO_RUN_DIR, 0755);
    FILE* f = fopen(EVO_RUN_DIR "/plugin.log", "a");
    if (f) {
        fprintf(f, "[%ld] %s\n", (long)time(0), msg);
        fclose(f);
    }
}

__attribute__((constructor))
static void aa_plugin_on_load(void) {
    plugin_marker("/tmp/aaplugin_loaded", "libAAPlugin.so " EVO_AA_VERSION " dlopened");
}

/* Optional runtime-resolved symbols for vehicle.location / mmi.language (no hard link dep) */
typedef bmw::Delegate<bool, const bmw::Parcel&> ParcelDelegate;
typedef bmw::Delegate<bool, const bmw::Map<unsigned int, bmw::Variant>&> MapDelegate;
typedef void (*FnAddDataUpdate)(bmw::PluginApp*, unsigned int, const ParcelDelegate&);
typedef void (*FnActivateData)(bmw::PluginApp*, unsigned int, bool);
typedef bool (*FnReadWString)(const bmw::Parcel*, void*);
typedef void (*FnWStringCtorDtor)(void*);
typedef const unsigned short* (*FnWStringCStr)(const void*);

class AAPluginApp;

/* Self-rescheduling UI-thread poller (strictly single-threaded; safe teardown via dying_). */
class DaemonPoller : public bmw::Runnable {
public:
    DaemonPoller(AAPluginApp* app, unsigned int ms) : app_(app), ms_(ms), alive_(true) {}
    virtual ~DaemonPoller() {}
    void cancel(void) { alive_ = false; }
    virtual void run(void);
private:
    AAPluginApp* app_;
    unsigned int ms_;
    bool alive_;
};

class AAPluginApp : public bmw::PluginApp {
public:
    AAPluginApp(bmw::IDispatcher& d, bmw::BasicString<char> name,
                unsigned int maj, unsigned int mn, bmw::RHMIInterfaceVersion rhmi,
                const bmw::Bundle& cfg, const bmw::Bundle& res);
    virtual ~AAPluginApp();

    virtual bool onInit();
    virtual bool onFinalize();
    virtual bool stop();
    virtual bool handleEventWithMap(unsigned int state, unsigned int event,
                                    const bmw::Map<unsigned int, bmw::Variant>& m);

    /* Action handlers (UI thread) */
    bool onConnect(const bmw::Parcel&);
    bool onDisconnect(const bmw::Parcel&);
    bool onScreenMode(const bmw::Parcel&);
    bool onAudioMode(const bmw::Parcel&);
    bool onLogging(const bmw::Parcel&);
    bool onAutoconnect(const bmw::Parcel&);
    bool onOptShowAA(const bmw::Parcel&);
    bool onOptTouch(const bmw::Parcel&);

    /* State focus / visibility & optional key handlers (UI thread) */
    bool onMainFocus(const bmw::Map<unsigned int, bmw::Variant>&);
    bool onActiveFocus(const bmw::Map<unsigned int, bmw::Variant>&);
    bool onActiveVisible(const bmw::Map<unsigned int, bmw::Variant>&);
    bool onTerminalKeys(const bmw::Map<unsigned int, bmw::Variant>&);

    /* Optional GPS / Language RHMI data handlers */
    bool onLocationUpdate(const bmw::Parcel&);
    bool onLanguageUpdate(const bmw::Parcel&);

    /* Periodic UI-thread tick driven by DaemonPoller */
    bool onPollTick(void);

private:
    void initIpc(void);
    void loadKeymap(void);
    void loadPersistentCfg(void);
    void saveScreenMode(void);
    void setButtonEnabled(unsigned int comp, bool enabled);
    void refreshUi(const char* statusOverride);
    void spawnDaemon(void);
    void stopDaemon(bool sendByeBye);
    void ensurePoller(void);
    void cancelPoller(void);
    void initOptionalDataHooks(void);

    evo_ipc_t* ipc_;
    DaemonPoller* poller_;
    pid_t daemon_pid_;
    bool dying_;
    bool user_disconnected_;
    bool aa_screen_focused_;
    bool logs_on_;
    bool usb_audio_;
    bool autoconnect_;
    bool touch_on_;
    unsigned int screen_mode_;
    unsigned int last_status_seq_;
    unsigned int last_state_;
    unsigned int auto_ticks_;
    int lang_;
    int lang_raw_;
    unsigned short keymap_[64];
    char last_status_msg_[128];

    /* Optional dlsym pointers */
    FnActivateData    fn_activate_data_;
    FnReadWString     fn_read_wstr_;
    FnWStringCtorDtor fn_wstr_ctor_;
    FnWStringCtorDtor fn_wstr_dtor_;
    FnWStringCStr     fn_wstr_cstr_;
    bool gps_hook_ok_;
    bool lang_hook_ok_;
    bool gps_active_;
};

AAPluginApp::AAPluginApp(bmw::IDispatcher& d, bmw::BasicString<char> name,
                         unsigned int maj, unsigned int mn, bmw::RHMIInterfaceVersion rhmi,
                         const bmw::Bundle& cfg, const bmw::Bundle& res)
    : bmw::PluginApp(d, name, maj, mn, rhmi, cfg, res),
      ipc_(0), poller_(0), daemon_pid_(0), dying_(false),
      user_disconnected_(false), aa_screen_focused_(false),
      logs_on_(false), usb_audio_(false), autoconnect_(false), touch_on_(false),
      screen_mode_(EVO_MODE_CID_1280x480), last_status_seq_(0), last_state_(EVO_STATE_IDLE),
      auto_ticks_(0), lang_(EVO_EN), lang_raw_(0),
      fn_activate_data_(0), fn_read_wstr_(0), fn_wstr_ctor_(0),
      fn_wstr_dtor_(0), fn_wstr_cstr_(0),
      gps_hook_ok_(false), lang_hook_ok_(false), gps_active_(false) {
    memset(keymap_, 0, sizeof keymap_);
    snprintf(last_status_msg_, sizeof last_status_msg_, "%s", "Idle - Press Connect");
}

AAPluginApp::~AAPluginApp() {
    dying_ = true;
    cancelPoller();
    stopDaemon(false);
    if (ipc_) {
        munmap(ipc_, sizeof(evo_ipc_t));
        ipc_ = 0;
    }
}

void AAPluginApp::initIpc(void) {
    if (ipc_) return;
    int fd = shm_open(EVO_IPC_SHM_NAME, O_RDWR | O_CREAT, 0666);
    if (fd < 0) return;
    if (ftruncate(fd, (off_t)sizeof(evo_ipc_t)) != 0) { close(fd); return; }
    void* m = mmap(0, sizeof(evo_ipc_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return;
    ipc_ = static_cast<evo_ipc_t*>(m);
    if (ipc_->magic != EVO_IPC_MAGIC || ipc_->version != EVO_IPC_VERSION) {
        memset(ipc_, 0, sizeof *ipc_);
        ipc_->version = EVO_IPC_VERSION;
        ipc_->want_display = 1u;
        evo_mem_barrier();
        ipc_->magic = EVO_IPC_MAGIC;
    }
}

void AAPluginApp::loadKeymap(void) {
    memset(keymap_, 0, sizeof keymap_);
    /* Default BMW iDrive controller keycodes -> Android KeyEvent codes */
    keymap_[2]  = 4;  /* BACK        -> KEYCODE_BACK */
    keymap_[8]  = 23; /* PUSH        -> KEYCODE_DPAD_CENTER */
    keymap_[9]  = 19; /* NORTH / UP  -> KEYCODE_DPAD_UP */
    keymap_[10] = 20; /* SOUTH / DN  -> KEYCODE_DPAD_DOWN */
    keymap_[11] = 21; /* WEST / LEFT -> KEYCODE_DPAD_LEFT */
    keymap_[12] = 22; /* EAST / RGHT -> KEYCODE_DPAD_RIGHT */

    char p[256];
    make_path(p, sizeof p, data_dir_path(), EVO_CFG_KEYMAP);
    FILE* f = fopen(p, "r");
    if (!f) return;
    int k = 0, a = 0;
    while (fscanf(f, "%d %d", &k, &a) == 2) {
        if (k >= 0 && k < 64 && a > 0 && a < 65535) keymap_[k] = (unsigned short)a;
    }
    fclose(f);
}

void AAPluginApp::loadPersistentCfg(void) {
    const char* dir = data_dir_path();
    logs_on_     = file_exists_in(dir, EVO_SW_LOGS_ON);
    usb_audio_   = file_exists_in(dir, EVO_SW_AAUDIO_ON);
    autoconnect_ = file_exists_in(dir, EVO_SW_AUTO_ON);
    touch_on_    = file_exists_in(dir, EVO_SW_TOUCH_ON);

    char p[256];
    make_path(p, sizeof p, dir, EVO_CFG_SCREEN_MODE);
    FILE* f = fopen(p, "r");
    if (f) {
        int m = 0;
        if (fscanf(f, "%d", &m) == 1 && m >= 0 && m < EVO_SCREEN_MODE_COUNT) {
            screen_mode_ = (unsigned int)m;
        }
        fclose(f);
    }

    if (ipc_) {
        ipc_->screen_mode  = screen_mode_;
        ipc_->usb_audio    = usb_audio_ ? 1u : 0u;
        ipc_->logs_enabled = logs_on_   ? 1u : 0u;
    }
}

void AAPluginApp::saveScreenMode(void) {
    char b[16];
    snprintf(b, sizeof b, "%u\n", screen_mode_);
    write_text_file(data_dir_path(), EVO_CFG_SCREEN_MODE, b);
    if (ipc_) ipc_->screen_mode = screen_mode_;
}

void AAPluginApp::setButtonEnabled(unsigned int comp, bool enabled) {
    bmw::Parcel p(enabled);
    setProperty(comp, (unsigned int)PROP_SELECTABLE, p);
}

void AAPluginApp::refreshUi(const char* statusOverride) {
    if (statusOverride && statusOverride[0]) {
        snprintf(last_status_msg_, sizeof last_status_msg_, "%s", statusOverride);
    }

    const char* status_tr = evo_tr(lang_, last_status_msg_);
    updateModel((unsigned int)MDL_STATUS_LINE, bmw::BasicString<char>(status_tr));

    /* Multi-line Richtext list (1 row x 1 cell — proven NBT EVO pattern, never empty!) */
    char detail[768];
    const char* dec  = (ipc_ && ipc_->decoder_name[0])   ? ipc_->decoder_name   : "auto";
    const char* trns = (ipc_ && ipc_->transport_name[0]) ? ipc_->transport_name : "usb";
    const char* res  = (ipc_ && ipc_->result_text[0])    ? ipc_->result_text    : "-";
    unsigned int frames = ipc_ ? ipc_->video_frames : 0u;
    unsigned int drops  = ipc_ ? ipc_->video_drops  : 0u;

    snprintf(detail, sizeof detail,
             "Status: %s\n"
             "Screen: %s | Audio: %s\n"
             "Auto: %s | Touch: %s | Logs: %s\n"
             "Link: %s | Dec: %s | Frames: %u (drop %u)\n"
             "Last: %s",
             status_tr,
             kModeNames[screen_mode_ < EVO_SCREEN_MODE_COUNT ? screen_mode_ : 0u],
             usb_audio_   ? "AA USB" : "BT A2DP",
             autoconnect_ ? "ON" : "OFF",
             touch_on_    ? "ON" : "OFF",
             logs_on_     ? "ON" : "OFF",
             trns, dec, frames, drops, res);

    bmw::DataTable<1> tbl;
    tbl.at(0, 0).m_impl = new bmw::Variant::ObjectContainer<bmw::BasicString<char> >(
        bmw::BasicString<char>(detail));
    updateModel((unsigned int)MDL_DETAIL_TEXT, tbl);

    bool running = (daemon_pid_ > 0);
    setButtonEnabled((unsigned int)COMP_BTN_DISCONN, running);
}

void AAPluginApp::ensurePoller(void) {
    if (dying_ || poller_) return;
    poller_ = new DaemonPoller(this, 250u);
    post(poller_, 250u);
}

void AAPluginApp::cancelPoller(void) {
    if (poller_) {
        poller_->cancel();
        poller_ = 0;
    }
}

void AAPluginApp::spawnDaemon(void) {
    if (daemon_pid_ > 0) return;

    const char* bin = daemon_bin_path();
    if (access(bin, X_OK) != 0) {
        plog(logs_on_, "nbtevo_aa binary missing or not executable");
        refreshUi("Daemon binary missing");
        return;
    }

    initIpc();
    if (ipc_) {
        ipc_->want_display = 1u;
        ipc_->screen_mode  = screen_mode_;
        ipc_->usb_audio    = usb_audio_ ? 1u : 0u;
        ipc_->logs_enabled = logs_on_   ? 1u : 0u;
        ipc_->result_text[0] = 0;
    }

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);

    char mode_arg[16];
    snprintf(mode_arg, sizeof mode_arg, "%u", screen_mode_);
    char* argv[] = {
        (char*)bin,
        (char*)"--data-dir",    (char*)data_dir_path(),
        (char*)"--screen-mode", mode_arg,
        0
    };

    pid_t pid = 0;
    int rc = posix_spawn(&pid, bin, &fa, 0, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0 || pid <= 0) {
        plog(logs_on_, "posix_spawn(nbtevo_aa) failed");
        refreshUi("Failed to start daemon");
        return;
    }

    daemon_pid_ = pid;
    plog(logs_on_, "spawned nbtevo_aa daemon");
    if (gps_hook_ok_ && !gps_active_ && fn_activate_data_) {
        fn_activate_data_(this, (unsigned int)MDL_LOCATION, true);
        gps_active_ = true;
    }
    refreshUi("Waiting for phone...");
    ensurePoller();
}

void AAPluginApp::stopDaemon(bool sendByeBye) {
    if (ipc_) {
        ipc_->want_display = 0u;
        if (sendByeBye) evo_ipc_send_cmd(ipc_, EVO_CMD_DISCONNECT);
        else            evo_ipc_send_cmd(ipc_, EVO_CMD_STOP_DAEMON);
    }
    if (daemon_pid_ > 0 && !sendByeBye) {
        kill(daemon_pid_, SIGTERM);
        int st = 0;
        if (waitpid(daemon_pid_, &st, WNOHANG) == daemon_pid_) daemon_pid_ = 0;
    }
}

/* ---------------- Action handlers (all UI thread) ---------------- */
bool AAPluginApp::onConnect(const bmw::Parcel&) {
    user_disconnected_ = false;
    plog(logs_on_, "onConnect");
    if (daemon_pid_ > 0) {
        /* Already running in background -> bring display back */
        if (ipc_) {
            ipc_->want_display = 1u;
            evo_ipc_send_cmd(ipc_, EVO_CMD_SHOW_DISPLAY);
        }
        triggerEvent((unsigned int)EVT_FOCUS_AA);
        return true;
    }
    spawnDaemon();
    return true;
}

bool AAPluginApp::onDisconnect(const bmw::Parcel&) {
    user_disconnected_ = true;
    plog(logs_on_, "onDisconnect");
    if (daemon_pid_ > 0) {
        stopDaemon(true);
        refreshUi("Disconnecting...");
    } else {
        refreshUi("Idle - Press Connect");
    }
    return true;
}

bool AAPluginApp::onScreenMode(const bmw::Parcel&) {
    /* Cycle 0..3 without `%` (no __umodsi3!) */
    screen_mode_ = screen_mode_ + 1u;
    if (screen_mode_ >= (unsigned int)EVO_SCREEN_MODE_COUNT) screen_mode_ = 0u;
    saveScreenMode();
    plog(logs_on_, "screen mode changed");
    refreshUi(0);
    return true;
}

bool AAPluginApp::onAudioMode(const bmw::Parcel&) {
    const char* dir = data_dir_path();
    usb_audio_ = !usb_audio_;
    if (usb_audio_) touch_file(dir, EVO_SW_AAUDIO_ON);
    else            remove_file(dir, EVO_SW_AAUDIO_ON);
    if (ipc_) ipc_->usb_audio = usb_audio_ ? 1u : 0u;
    /* Media channel is negotiated during Service Discovery -> reconnect if active */
    if (daemon_pid_ > 0) stopDaemon(true);
    refreshUi(0);
    return true;
}

bool AAPluginApp::onLogging(const bmw::Parcel&) {
    const char* dir = data_dir_path();
    logs_on_ = !logs_on_;
    if (logs_on_) {
        touch_file(dir, EVO_SW_LOGS_ON);
        plog(true, "=== AAPlugin logs enabled (" EVO_AA_VERSION ") ===");
    } else {
        remove_file(dir, EVO_SW_LOGS_ON);
    }
    if (ipc_) ipc_->logs_enabled = logs_on_ ? 1u : 0u;
    refreshUi(0);
    return true;
}

bool AAPluginApp::onAutoconnect(const bmw::Parcel&) {
    const char* dir = data_dir_path();
    autoconnect_ = !autoconnect_;
    if (autoconnect_) {
        touch_file(dir, EVO_SW_AUTO_ON);
        user_disconnected_ = false;
        ensurePoller();
    } else {
        remove_file(dir, EVO_SW_AUTO_ON);
    }
    refreshUi(0);
    return true;
}

bool AAPluginApp::onOptShowAA(const bmw::Parcel&) {
    if (daemon_pid_ > 0 && ipc_) {
        ipc_->want_display = 1u;
        evo_ipc_send_cmd(ipc_, EVO_CMD_SHOW_DISPLAY);
        triggerEvent((unsigned int)EVT_FOCUS_AA);
    }
    return true;
}

bool AAPluginApp::onOptTouch(const bmw::Parcel&) {
    const char* dir = data_dir_path();
    touch_on_ = !touch_on_;
    if (touch_on_) touch_file(dir, EVO_SW_TOUCH_ON);
    else           remove_file(dir, EVO_SW_TOUCH_ON);
    refreshUi(0);
    return true;
}

/* ---------------- State focus/visibility & optional terminalUI keys ---------------- */
static bool map_read_bool(const bmw::Map<unsigned int, bmw::Variant>& m, unsigned int key, bool fallback) {
    const bmw::Variant* v = m.find(key);
    if (!v || !v->m_impl) return fallback;
    return reinterpret_cast<const unsigned char*>(v->m_impl)[4] != 0;
}

bool AAPluginApp::onMainFocus(const bmw::Map<unsigned int, bmw::Variant>& m) {
    if (map_read_bool(m, 4u, false)) {
        aa_screen_focused_ = false;
        if (ipc_) ipc_->want_display = 0u;
        refreshUi(0);
    }
    return false;
}

bool AAPluginApp::onActiveFocus(const bmw::Map<unsigned int, bmw::Variant>& m) {
    bool focused = map_read_bool(m, 4u, false);
    aa_screen_focused_ = focused;
    if (ipc_ && daemon_pid_ > 0) {
        ipc_->want_display = focused ? 1u : 0u;
        evo_ipc_send_cmd(ipc_, focused ? EVO_CMD_SHOW_DISPLAY : EVO_CMD_HIDE_DISPLAY);
    }
    plog(logs_on_, focused ? "AA screen focused -> display ON" : "AA screen unfocused -> display OFF");
    return false;
}

bool AAPluginApp::onActiveVisible(const bmw::Map<unsigned int, bmw::Variant>& m) {
    bool vis = map_read_bool(m, 23u, false);
    if (!vis && ipc_ && daemon_pid_ > 0) {
        aa_screen_focused_ = false;
        ipc_->want_display = 0u;
        evo_ipc_send_cmd(ipc_, EVO_CMD_HIDE_DISPLAY);
        plog(logs_on_, "AA screen hidden (PDC/MENU) -> display OFF");
    }
    return false;
}

bool AAPluginApp::onTerminalKeys(const bmw::Map<unsigned int, bmw::Variant>& m) {
    if (!ipc_ || daemon_pid_ <= 0) return false;
    const bmw::Variant* v11 = m.find(11u);
    if (!v11 || !v11->m_impl) return false;
    unsigned int raw = reinterpret_cast<const unsigned int*>(v11->m_impl)[1];
    unsigned int key = raw & 0xffffu;
    unsigned int steps = raw >> 16;
    if (steps == 0u) steps = 1u;

    bool down = map_read_bool(m, 12u, true);
    if (key == 13u) {
        evo_ipc_push_plugin_input(ipc_, EVO_IN_REL, 65536, (int)steps);
    } else if (key == 14u) {
        evo_ipc_push_plugin_input(ipc_, EVO_IN_REL, 65536, -(int)steps);
    } else if (key < 64u && keymap_[key]) {
        evo_ipc_push_plugin_input(ipc_, EVO_IN_KEY, (int)keymap_[key], down ? 1 : 0);
    }
    return true;
}

bool AAPluginApp::handleEventWithMap(unsigned int state, unsigned int event,
                                     const bmw::Map<unsigned int, bmw::Variant>& m) {
    if (logs_on_) {
        char b[96];
        snprintf(b, sizeof b, "HMI event state=%u evt=%u", state, event);
        plog(true, b);
    }
    return bmw::PluginApp::handleEventWithMap(state, event, m);
}

/* ---------------- Optional RHMI GPS & Language data hooks ---------------- */
static int parse_signed_int(const char** pp, int* out) {
    const char* s = *pp;
    int neg = 0, any = 0;
    unsigned int u = 0;
    if (*s == '-') { neg = 1; ++s; }
    while (*s >= '0' && *s <= '9') { u = u * 10u + (unsigned int)(*s++ - '0'); any = 1; }
    *out = neg ? -(int)u : (int)u;
    *pp = s;
    return any;
}

bool AAPluginApp::onLocationUpdate(const bmw::Parcel& p) {
    if (!gps_hook_ok_ || !ipc_ || daemon_pid_ <= 0) return true;
    unsigned int ws[4] = {0, 0, 0, 0};
    char text[64];
    unsigned int n = 0;
    fn_wstr_ctor_(ws);
    const unsigned short* w = fn_read_wstr_(&p, ws) ? fn_wstr_cstr_(ws) : 0;
    for (; w && w[n] && n + 1u < sizeof text; ++n) text[n] = (char)w[n];
    text[n] = 0;
    fn_wstr_dtor_(ws);

    const char* cur = text;
    int lat = 0, lon = 0;
    if (w && parse_signed_int(&cur, &lat) && *cur++ == ',' && parse_signed_int(&cur, &lon)) {
        if (lat || lon) {
            ipc_->gps_lat_raw = lat;
            ipc_->gps_lon_raw = lon;
            evo_mem_barrier();
            ipc_->gps_seq = ipc_->gps_seq + 1u;
        }
    }
    return true;
}

bool AAPluginApp::onLanguageUpdate(const bmw::Parcel& p) {
    unsigned int v = 0;
    if (!p.readUInt32(v)) {
        int iv = 0;
        if (!p.readInt32(iv) || iv <= 0) return true;
        v = (unsigned int)iv;
    }
    if ((int)v != lang_raw_) {
        lang_raw_ = (int)v;
        int nl = evo_lang_from_bmw((int)v);
        if (nl != lang_) {
            lang_ = nl;
            refreshUi(0);
        }
    }
    return true;
}

void AAPluginApp::initOptionalDataHooks(void) {
    void* self = dlopen(0, RTLD_LAZY);
    if (!self) return;
    FnAddDataUpdate add_du = (FnAddDataUpdate)dlsym(
        self, "_ZN3bmw9PluginApp20addDataUpdateHandlerEjRKNS_8DelegateIbRKNS_6ParcelEvvvEE");
    fn_activate_data_ = (FnActivateData)dlsym(self, "_ZN3bmw9PluginApp18activateDataUpdateEjb");
    fn_read_wstr_     = (FnReadWString)dlsym(self, "_ZNK3bmw6Parcel11readWStringERNS_11BasicStringItEE");
    fn_wstr_ctor_     = (FnWStringCtorDtor)dlsym(self, "_ZN3bmw11BasicStringItEC1Ev");
    fn_wstr_dtor_     = (FnWStringCtorDtor)dlsym(self, "_ZN3bmw11BasicStringItED1Ev");
    fn_wstr_cstr_     = (FnWStringCStr)dlsym(self, "_ZNK3bmw11BasicStringItE5c_strEv");

    if (add_du && fn_activate_data_ && fn_read_wstr_ && fn_wstr_ctor_ && fn_wstr_dtor_ && fn_wstr_cstr_) {
        ParcelDelegate dg;
        dg.m_obj  = this;
        dg.m_exec = &ParcelDelegate::execImpl<AAPluginApp, &AAPluginApp::onLocationUpdate>;
        add_du(this, (unsigned int)MDL_LOCATION, dg);
        gps_hook_ok_ = true;
    }
    if (add_du && fn_activate_data_) {
        ParcelDelegate dl;
        dl.m_obj  = this;
        dl.m_exec = &ParcelDelegate::execImpl<AAPluginApp, &AAPluginApp::onLanguageUpdate>;
        add_du(this, (unsigned int)MDL_LANGUAGE, dl);
        fn_activate_data_(this, (unsigned int)MDL_LANGUAGE, true);
        lang_hook_ok_ = true;
    }
}

/* ---------------- Periodic UI-thread poller tick ---------------- */
bool AAPluginApp::onPollTick(void) {
    if (dying_) return false;

    if (daemon_pid_ > 0) {
        int st = 0;
        pid_t r = waitpid(daemon_pid_, &st, WNOHANG);
        if (r == daemon_pid_ || (r < 0)) {
            daemon_pid_ = 0;
            plog(logs_on_, "nbtevo_aa exited");
            if (aa_screen_focused_) {
                aa_screen_focused_ = false;
                triggerEvent((unsigned int)EVT_FOCUS_MAIN);
            }
            const char* msg = (ipc_ && ipc_->status_text[0]) ? ipc_->status_text : "Session ended";
            refreshUi(msg);
            return autoconnect_ && !user_disconnected_;
        }

        /* Sync status / video transitions from lock-free SHM */
        if (ipc_ && ipc_->magic == EVO_IPC_MAGIC) {
            if (ipc_->state == EVO_STATE_VIDEO_ON && last_state_ != EVO_STATE_VIDEO_ON) {
                ipc_->want_display = 1u;
                triggerEvent((unsigned int)EVT_FOCUS_AA);
            } else if (ipc_->state == EVO_STATE_VIDEO_ON && !ipc_->projected && aa_screen_focused_) {
                /* User pressed "Exit to BMW" inside Android Auto */
                aa_screen_focused_ = false;
                ipc_->want_display = 0u;
                triggerEvent((unsigned int)EVT_FOCUS_MAIN);
            }
            if (ipc_->status_seq != last_status_seq_ || ipc_->state != last_state_) {
                last_status_seq_ = ipc_->status_seq;
                last_state_      = ipc_->state;
                refreshUi(ipc_->status_text[0] ? ipc_->status_text : 0);
            }
        }
        return true;
    }

    /* Autoconnect (wait ~10 s after boot, then retry every ~3 s when idle) */
    if (autoconnect_ && !user_disconnected_) {
        auto_ticks_++;
        if (auto_ticks_ >= 40u && (auto_ticks_ & 15u) == 0u) {
            spawnDaemon();
        }
        return true;
    }
    return false;
}

void DaemonPoller::run(void) {
    if (!alive_ || !app_) {
        delete this;
        return;
    }
    if (app_->onPollTick()) {
        app_->post(this, ms_);
        return;
    }
    delete this;
}

/* ---------------- Plugin lifecycle ---------------- */
bool AAPluginApp::onInit(void) {
    initIpc();
    loadKeymap();
    loadPersistentCfg();

    plog(logs_on_, "AAPlugin onInit (" EVO_AA_VERSION ")");

    /* Bind raActions */
    ParcelDelegate d;
    d.m_obj = this;
    d.m_exec = &ParcelDelegate::execImpl<AAPluginApp, &AAPluginApp::onConnect>;
    addHandler((unsigned int)ACT_CONNECT, d);
    d.m_exec = &ParcelDelegate::execImpl<AAPluginApp, &AAPluginApp::onDisconnect>;
    addHandler((unsigned int)ACT_DISCONNECT, d);
    d.m_exec = &ParcelDelegate::execImpl<AAPluginApp, &AAPluginApp::onScreenMode>;
    addHandler((unsigned int)ACT_SCREEN_MODE, d);
    d.m_exec = &ParcelDelegate::execImpl<AAPluginApp, &AAPluginApp::onAudioMode>;
    addHandler((unsigned int)ACT_AUDIO_MODE, d);
    d.m_exec = &ParcelDelegate::execImpl<AAPluginApp, &AAPluginApp::onLogging>;
    addHandler((unsigned int)ACT_LOGGING, d);
    d.m_exec = &ParcelDelegate::execImpl<AAPluginApp, &AAPluginApp::onAutoconnect>;
    addHandler((unsigned int)ACT_AUTOCONNECT, d);
    d.m_exec = &ParcelDelegate::execImpl<AAPluginApp, &AAPluginApp::onOptShowAA>;
    addHandler((unsigned int)ACT_OPT_SHOW, d);
    d.m_exec = &ParcelDelegate::execImpl<AAPluginApp, &AAPluginApp::onOptTouch>;
    addHandler((unsigned int)ACT_OPT_TOUCH, d);

    /* Bind state focus & visibility maps */
    MapDelegate md;
    md.m_obj = this;
    md.m_exec = &MapDelegate::execImpl<AAPluginApp, &AAPluginApp::onMainFocus>;
    addHandlerWithMap((unsigned int)STATE_MAIN, (unsigned int)HMI_EVT_FOCUS, md);
    md.m_exec = &MapDelegate::execImpl<AAPluginApp, &AAPluginApp::onActiveFocus>;
    addHandlerWithMap((unsigned int)STATE_AA_ACTIVE, (unsigned int)HMI_EVT_FOCUS, md);
    md.m_exec = &MapDelegate::execImpl<AAPluginApp, &AAPluginApp::onActiveVisible>;
    addHandlerWithMap((unsigned int)STATE_AA_ACTIVE, (unsigned int)HMI_EVT_VISIBILITY, md);
    md.m_exec = &MapDelegate::execImpl<AAPluginApp, &AAPluginApp::onTerminalKeys>;
    addHandlerWithMap((unsigned int)ACT_AA_KEYS, md);

    initOptionalDataHooks();

    /* Seed models with non-empty initial text (no heavy work in onInit!) */
    refreshUi("Idle - Press Connect");
    if (autoconnect_) ensurePoller();
    return true;
}

bool AAPluginApp::stop(void) {
    dying_ = true;
    cancelPoller();
    stopDaemon(false);
    return bmw::PluginApp::stop();
}

bool AAPluginApp::onFinalize(void) {
    dying_ = true;
    cancelPoller();
    stopDaemon(false);
    return true;
}

/* ---------------- Loader entry point ---------------- */
static bmw::PluginApp* aa_create(bmw::IDispatcher& d, const char* nm,
                                 const bmw::Bundle& cfg, const bmw::Bundle& res) {
    plugin_marker("/tmp/aaplugin_created", "AAPlugin create() called");
    bmw::RHMIInterfaceVersion v;
    v.value = 1u;
    return new AAPluginApp(d, bmw::BasicString<char>(nm), 1u, 0u, v, cfg, res);
}

static void aa_destroy(bmw::PluginApp* app) {
    delete app;
}

extern "C" {
PluginAppInfo pluginAppInfo = {
    1u,
    "AAPlugin",
    "nbtevo-aa",
    1u,
    aa_create,
    aa_destroy
};
}
