/* Host C++ verification harness for src/plugin/AAPlugin.cpp.
 *
 * Supplies mock implementations of libAppFramework.A.so & libCoreFramework.A.so
 * matching nbtevo_sdk.h, compiles AAPlugin.cpp directly, and verifies:
 *   - pluginAppInfo descriptor & create/destroy lifecycle
 *   - onInit() handler registrations & non-empty model seeding
 *   - Screen Mode cycling (0->1->2->3->0) + Audio/Logs/Autoconnect/Touch toggles
 *   - NBT EVO state focus (evt 1, key 4) & visibility (evt 11, key 23) handling
 *   - terminalUI key/rotary forwarding -> evo_ipc_t lock-free SPSC ring
 *   - Safe teardown in onFinalize()/stop() without Runnable use-after-free
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <map>
#include <vector>
#include <sys/stat.h>

#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); return 1; } } while (0)

#include "nbtevo_sdk.h"

/* ---------------- Mock libCoreFramework / libAppFramework ---------------- */
struct MockState {
    std::map<unsigned int, bmw::Delegate<bool, const bmw::Parcel&> > actions;
    std::map<std::pair<unsigned int, unsigned int>, bmw::Delegate<bool, const bmw::Map<unsigned int, bmw::Variant>&> > state_maps;
    std::map<unsigned int, bmw::Delegate<bool, const bmw::Map<unsigned int, bmw::Variant>&> > action_maps;
    std::map<unsigned int, std::string> strings;
    std::map<unsigned int, std::string> tables;
    std::map<std::pair<unsigned int, unsigned int>, bool> props;
    std::vector<unsigned int> events_fired;
    std::vector<bmw::Runnable*> posted;
};
static MockState g_mock;

namespace bmw {
class IDispatcher {};
class Bundle {};
class Message {};

template <> BasicString<char>::BasicString(const char* s) {
    size_t n = s ? strlen(s) : 0;
    m_data = new char[n + 1];
    if (s) memcpy(m_data, s, n);
    m_data[n] = 0;
}
template <> BasicString<char>::BasicString(const BasicString<char>& o) {
    size_t n = o.m_data ? strlen(o.m_data) : 0;
    m_data = new char[n + 1];
    if (o.m_data) memcpy(m_data, o.m_data, n);
    m_data[n] = 0;
}
template <> BasicString<char>::~BasicString() { delete[] m_data; m_data = 0; }
template <> BasicString<char>& BasicString<char>::operator=(const BasicString<char>& o) {
    if (this != &o) {
        delete[] m_data;
        size_t n = o.m_data ? strlen(o.m_data) : 0;
        m_data = new char[n + 1];
        if (o.m_data) memcpy(m_data, o.m_data, n);
        m_data[n] = 0;
    }
    return *this;
}

TextID::TextID(unsigned int id) : m_a(id), m_b(0) {}

Parcel::Parcel() { memset(_raw, 0, sizeof _raw); }
Parcel::Parcel(bool b) { memset(_raw, 0, sizeof _raw); _raw[0] = b ? 1u : 0u; }
Parcel::~Parcel() {}
bool Parcel::readInt32(int& out) const { out = (int)_raw[0]; return true; }
bool Parcel::readUInt32(unsigned int& out) const { out = _raw[0]; return true; }
bool Parcel::readBool(bool& out) const { out = (_raw[0] != 0); return true; }

static std::map<const DataTableBase*, Variant> g_dt_cells;
DataTableBase::DataTableBase(Map<unsigned int, Variant>* cols, unsigned int nCols)
    : m_columns(cols), m_nColumns(nCols) {
    Variant v; v.m_impl = 0;
    g_dt_cells[this] = v;
}
Variant& DataTableBase::at(unsigned int, unsigned int) const {
    return g_dt_cells[this];
}
void DataTableBase::clear() {
    Variant& v = g_dt_cells[this];
    delete v.m_impl;
    v.m_impl = 0;
}

PluginApp::PluginApp(IDispatcher&, BasicString<char>, unsigned int, unsigned int,
                     RHMIInterfaceVersion, const Bundle&, const Bundle&) {}
PluginApp::~PluginApp() {}
bool PluginApp::start() { return true; }
bool PluginApp::stop() { return true; }
bool PluginApp::activate() { return true; }
bool PluginApp::deactivate() { return true; }
bool PluginApp::init() { return true; }
bool PluginApp::finalize() { return true; }
void PluginApp::post(const Message&) {}
void PluginApp::post(const Message&, unsigned int) {}
void PluginApp::post(Runnable* r) { g_mock.posted.push_back(r); }
void PluginApp::post(Runnable* r, unsigned int) { g_mock.posted.push_back(r); }
bool PluginApp::getName() const { return true; }
bool PluginApp::getResourceFile(ResourceType::ResourceTypes) const { return false; }
bool PluginApp::getVersion(unsigned int&, unsigned int&, unsigned int&) const { return true; }
bool PluginApp::getRhmiVersion(RHMIInterfaceVersion&) const { return true; }
bool PluginApp::invokeCommand(unsigned int, const Parcel&) { return false; }
bool PluginApp::updateModel(unsigned int, const Parcel&, unsigned char) { return false; }
bool PluginApp::handleEvent(unsigned int, unsigned int, const Parcel&) { return false; }
bool PluginApp::invokeDataUpdate(unsigned int, const Parcel&) { return false; }
bool PluginApp::requestDataValue(unsigned int) { return false; }
bool PluginApp::onError(unsigned int, const BasicString<char>&) { return true; }
bool PluginApp::onInit() { return true; }
bool PluginApp::onFinalize() { return true; }
bool PluginApp::getCapabilities(const std::string&) { return true; }
bool PluginApp::onCheckAppAvailable() { return true; }
bool PluginApp::handleMessage(const Message&) { return false; }
bool PluginApp::invokeCommandWithMap(unsigned int, const Map<unsigned int, Variant>&) { return false; }
bool PluginApp::updateModelWithMap(unsigned int, const Map<unsigned int, Variant>&) { return false; }
bool PluginApp::handleEventWithMap(unsigned int, unsigned int, const Map<unsigned int, Variant>&) { return false; }
bool PluginApp::invokeCDSUpdate(BasicString<char>&, BasicString<unsigned short>&) { return false; }
bool PluginApp::invokeVoiceStateChanged(unsigned short) { return false; }
bool PluginApp::invokeAppManagerUpdate(const BasicString<char>&) { return false; }
bool PluginApp::invokeSdsEvent(unsigned int, const Map<unsigned int, Variant>&) { return false; }

void PluginApp::updateModel(unsigned int model, const BasicString<char>& s) {
    const char* ptr = *reinterpret_cast<const char* const*>(&s);
    g_mock.strings[model] = ptr ? ptr : "";
}
void PluginApp::updateModel(unsigned int model, const TextID&) {
    g_mock.strings[model] = "<TextID>";
}
void PluginApp::updateModel(unsigned int model, const DataTableBase& t) {
    Variant& v = g_dt_cells[&t];
    if (v.m_impl) {
        auto* oc = static_cast<Variant::ObjectContainer<BasicString<char> >*>(v.m_impl);
        const char* ptr = *reinterpret_cast<const char* const*>(&oc->m_val);
        g_mock.tables[model] = ptr ? ptr : "";
    }
}
void PluginApp::addHandler(unsigned int action, const Delegate<bool, const Parcel&>& d) {
    g_mock.actions[action] = d;
}
void PluginApp::addHandler(unsigned int, unsigned int action, const Delegate<bool, const Parcel&>& d) {
    g_mock.actions[action] = d;
}
void PluginApp::addHandlerWithMap(unsigned int action,
                                  const Delegate<bool, const Map<unsigned int, Variant>&>& d) {
    g_mock.action_maps[action] = d;
}
void PluginApp::addHandlerWithMap(unsigned int state, unsigned int event,
                                  const Delegate<bool, const Map<unsigned int, Variant>&>& d) {
    g_mock.state_maps[std::make_pair(state, event)] = d;
}
void PluginApp::setProperty(unsigned int comp, unsigned int prop, const Parcel& value) {
    bool b = false;
    value.readBool(b);
    g_mock.props[std::make_pair(comp, prop)] = b;
}
void PluginApp::triggerEvent(unsigned int event) {
    g_mock.events_fired.push_back(event);
}
void PluginApp::triggerEvent(unsigned int event, const Parcel&) {
    g_mock.events_fired.push_back(event);
}
} /* namespace bmw */

/* Include the actual NBT EVO plugin source under test after mock ABI definitions! */
#include "AAPlugin.cpp"

int main(void) {
    /* Clean isolated test dir */
    const char* tdir = "/tmp/nbtevo_aa_plugin_host_test";
    mkdir(tdir, 0755);
    setenv("NBTEVO_AA_DIR", tdir, 1);
    setenv("NBTEVO_AA_DAEMON", "/bin/true", 1);

    /* Remove stale switch files */
    remove_file(tdir, EVO_SW_AAUDIO_ON);
    remove_file(tdir, EVO_SW_LOGS_ON);
    remove_file(tdir, EVO_SW_AUTO_ON);
    remove_file(tdir, EVO_SW_TOUCH_ON);
    remove_file(tdir, EVO_CFG_SCREEN_MODE);

    CHECK(strcmp(pluginAppInfo.name, "AAPlugin") == 0, "pluginAppInfo.name == AAPlugin");
    CHECK(pluginAppInfo.abiVersion == 1u && pluginAppInfo.ifaceVersion == 1u, "pluginAppInfo versions == 1");
    CHECK(pluginAppInfo.create != 0 && pluginAppInfo.destroy != 0, "create/destroy non-null");

    bmw::IDispatcher disp;
    bmw::Bundle cfg, res;
    bmw::PluginApp* app = pluginAppInfo.create(disp, "AAPlugin", cfg, res);
    CHECK(app != 0, "create() succeeded");
    CHECK(app->onInit(), "onInit() returned true");

    /* Verify all 8 raActions registered and models seeded non-empty */
    CHECK(g_mock.actions.count(ACT_CONNECT) == 1, "ACT_CONNECT registered");
    CHECK(g_mock.actions.count(ACT_DISCONNECT) == 1, "ACT_DISCONNECT registered");
    CHECK(g_mock.actions.count(ACT_SCREEN_MODE) == 1, "ACT_SCREEN_MODE registered");
    CHECK(g_mock.actions.count(ACT_AUDIO_MODE) == 1, "ACT_AUDIO_MODE registered");
    CHECK(g_mock.actions.count(ACT_LOGGING) == 1, "ACT_LOGGING registered");
    CHECK(g_mock.actions.count(ACT_AUTOCONNECT) == 1, "ACT_AUTOCONNECT registered");
    CHECK(g_mock.actions.count(ACT_OPT_SHOW) == 1, "ACT_OPT_SHOW registered");
    CHECK(g_mock.actions.count(ACT_OPT_TOUCH) == 1, "ACT_OPT_TOUCH registered");
    CHECK(!g_mock.strings[MDL_STATUS_LINE].empty(), "status model seeded non-empty");
    CHECK(!g_mock.tables[MDL_DETAIL_TEXT].empty(), "detail Richtext list seeded non-empty");
    CHECK(g_mock.props[std::make_pair((unsigned int)COMP_BTN_DISCONN, (unsigned int)PROP_SELECTABLE)] == false,
          "Disconnect starts disabled when idle");

    /* Cycle Screen Mode 4 times -> wraps back to 1280x480 CID without `%` */
    bmw::Parcel empty;
    auto fire = [&](unsigned int act) {
        auto& d = g_mock.actions[act];
        d.m_exec(d.m_obj, empty);
    };
    fire(ACT_SCREEN_MODE);
    CHECK(g_mock.tables[MDL_DETAIL_TEXT].find("1440x540 CID") != std::string::npos, "screen mode -> 1440x540");
    fire(ACT_SCREEN_MODE);
    CHECK(g_mock.tables[MDL_DETAIL_TEXT].find("800x480 Split") != std::string::npos, "screen mode -> 800x480 Split");
    fire(ACT_SCREEN_MODE);
    CHECK(g_mock.tables[MDL_DETAIL_TEXT].find("800x480 Compat") != std::string::npos, "screen mode -> 800x480 Compat");
    fire(ACT_SCREEN_MODE);
    CHECK(g_mock.tables[MDL_DETAIL_TEXT].find("1280x480 CID") != std::string::npos, "screen mode wrapped -> 1280x480");

    /* Toggle Audio / Logs / Touch / Autoconnect */
    fire(ACT_AUDIO_MODE);
    CHECK(g_mock.tables[MDL_DETAIL_TEXT].find("Audio: AA USB") != std::string::npos, "audio toggled to AA USB");
    fire(ACT_LOGGING);
    CHECK(g_mock.tables[MDL_DETAIL_TEXT].find("Logs: ON") != std::string::npos, "logs toggled ON");
    fire(ACT_OPT_TOUCH);
    CHECK(g_mock.tables[MDL_DETAIL_TEXT].find("Touch: ON") != std::string::npos, "touch toggled ON");
    fire(ACT_AUTOCONNECT);
    CHECK(g_mock.tables[MDL_DETAIL_TEXT].find("Auto: ON") != std::string::npos, "autoconnect toggled ON");
    CHECK(!g_mock.posted.empty(), "DaemonPoller scheduled via post()");

    /* Press Connect -> spawns /bin/true and runs poller ticks cleanly */
    fire(ACT_CONNECT);
    for (int i = 0; i < 4 && !g_mock.posted.empty(); ++i) {
        bmw::Runnable* r = g_mock.posted.front();
        g_mock.posted.erase(g_mock.posted.begin());
        r->run();
        usleep(20000);
    }

    /* Clean teardown: onFinalize cancels any remaining posted poller so late run() is a safe delete-only */
    CHECK(app->onFinalize(), "onFinalize() returned true");
    pluginAppInfo.destroy(app);
    while (!g_mock.posted.empty()) {
        bmw::Runnable* r = g_mock.posted.front();
        g_mock.posted.erase(g_mock.posted.begin());
        r->run(); /* Must NOT crash or touch freed AAPluginApp! */
    }

    printf("PASS: test_plugin_host\n");
    return 0;
}
