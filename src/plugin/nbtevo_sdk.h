/* Reconstructed BMW NBT-Evo (ID5/ID6, QNX 6.5.0 / ARMv7 / GCC 4.4.2) HMI Plugin SDK header.
 * Derived directly from nbt-evo-toolkit/capabilities/plugins/reference/sdk/bmw_list.h
 * and 05-cxx-abi-and-data-types.md (MIT License).
 *
 * All layouts, manglings, and the 34-slot PluginApp primary vtable match
 * libAppFramework.A.so and libCoreFramework.A.so on NBT EVO (HU_NBT2).
 */
#ifndef NBTEVO_SDK_H
#define NBTEVO_SDK_H

#include <string>

namespace bmw {

class IDispatcher;
class Bundle;
class Message;
class IPluginApp;

/* Runnable: sizeof == 4 (vptr only). vtable = [~D1, ~D0, run()].
 * Inline empty dtor emits weak D2/D1/D0 (OEM libs omit D2).
 * Ownership: framework never frees it; one-shot must `delete this` at end of run(). */
class Runnable {
public:
    virtual ~Runnable() {}
    virtual void run() = 0;
};

namespace ResourceType {
    enum ResourceTypes { RESOURCE_TYPE_DUMMY = 0 };
}

/* BasicString<T>: 4-byte COW pointer (non-trivial -> passed by invisible ref). */
template <class T>
class BasicString {
    T* m_data;
public:
    BasicString(const T* s);
    BasicString(const BasicString& o);
    ~BasicString();
    BasicString& operator=(const BasicString&);
};

/* 4-byte trivial POD passed by value in one register. */
struct RHMIInterfaceVersion {
    unsigned int value;
};

/* 8-byte localized text-DB handle. */
class TextID {
    unsigned int m_a;
    unsigned int m_b;
public:
    TextID(unsigned int id);
};

/* Parcel: 20-byte opaque serialization buffer ({buf*, size, cap, vptr, pos}).
 * Do NOT add virtuals; copy/assign hidden to prevent shallow-copy double-free. */
class Parcel {
    unsigned int _raw[5];
public:
    Parcel();
    explicit Parcel(bool);
    ~Parcel();
    bool readInt32 (int&)          const;
    bool readUInt32(unsigned int&) const;
    bool readBool  (bool&)         const;
private:
    Parcel(const Parcel&);
    Parcel& operator=(const Parcel&);
};

template <class T> struct VariantTag;
template <> struct VariantTag< BasicString<char> > { enum { value = 34 }; };
template <> struct VariantTag< TextID >            { enum { value = 40 }; };

class Variant {
public:
    class IObjectContainer {
    public:
        virtual ~IObjectContainer();
        virtual unsigned int type() const = 0;
        virtual IObjectContainer* clone() const = 0;
    };
    template <class T>
    class ObjectContainer : public IObjectContainer {
    public:
        T m_val;
        ObjectContainer(const T& v) : m_val(v) {}
        virtual ~ObjectContainer() {}
        virtual unsigned int type() const { return (unsigned int)VariantTag<T>::value; }
        virtual IObjectContainer* clone() const { return new ObjectContainer<T>(m_val); }
    };
    IObjectContainer* m_impl;
};
inline Variant::IObjectContainer::~IObjectContainer() {}

/* Map<K, V>: 24-byte hash table. find() uses bit-shift long division (no `%` -> no __umodsi3). */
template <class K, class V>
class Map {
    void*        m_buckets;
    unsigned int m_bucketCount;
    unsigned int m_size;
    unsigned int m_f12;
    void*        m_memBlock;
    unsigned int m_f20;
public:
    Map() : m_buckets(0), m_bucketCount(17), m_size(0),
            m_f12(0), m_memBlock(0), m_f20(10) {}
    const V* find(unsigned int key) const {
        if (!m_buckets || !m_bucketCount) return 0;
        const unsigned int* node =
            static_cast<const unsigned int* const*>(m_buckets)[rem((key >> 4) | (key << 28), m_bucketCount)];
        for (; node; node = reinterpret_cast<const unsigned int*>(node[0])) {
            if (node[2] == key) return reinterpret_cast<const V*>(node + 3);
        }
        return 0;
    }
private:
    static unsigned int rem(unsigned int n, unsigned int d) {
        unsigned int r = 0;
        for (int i = 31; i >= 0; --i) {
            r = (r << 1) | ((n >> i) & 1u);
            if (r >= d) r -= d;
        }
        return r;
    }
};

class DataTableBase {
    Map<unsigned int, Variant>* m_columns;
    unsigned int                m_nColumns;
public:
    DataTableBase(Map<unsigned int, Variant>* cols, unsigned int nCols);
    Variant& at(unsigned int row, unsigned int col) const;
    void     clear();
};

template <int NCOLS>
class DataTable : public DataTableBase {
    Map<unsigned int, Variant> m_cols[NCOLS];
public:
    DataTable() : DataTableBase(m_cols, NCOLS) {}
    ~DataTable() { clear(); }
};

/* Delegate: 8-byte POD { m_obj, m_exec }. */
template <class R, class A1 = void, class A2 = void, class A3 = void, class A4 = void>
class Delegate {
public:
    void* m_obj;
    R (*m_exec)(void*, A1);
    template <class C, R (C::*M)(A1)>
    static R execImpl(void* self, A1 a) { return (static_cast<C*>(self)->*M)(a); }
};

/* PluginApp: 352-byte base + EXACT 34-slot primary vtable. */
class PluginApp {
    char _reserved[352 - sizeof(void*)];
public:
    PluginApp(IDispatcher& disp, BasicString<char> name,
              unsigned int major, unsigned int minor, RHMIInterfaceVersion rhmi,
              const Bundle& cfg, const Bundle& res);

    /* Non-virtual outbound helpers (UI thread ONLY!) */
    void updateModel(unsigned int model, const DataTableBase& t);
    void updateModel(unsigned int model, const BasicString<char>& s);
    void updateModel(unsigned int model, const TextID& t);
    void addHandler(unsigned int action, const Delegate<bool, const Parcel&>& d);
    void addHandler(unsigned int state, unsigned int action, const Delegate<bool, const Parcel&>& d);
    void addHandlerWithMap(unsigned int action,
                           const Delegate<bool, const Map<unsigned int, Variant>&>& d);
    void addHandlerWithMap(unsigned int state, unsigned int event,
                           const Delegate<bool, const Map<unsigned int, Variant>&>& d);
    void setProperty(unsigned int component, unsigned int prop, const Parcel& value);
    void triggerEvent(unsigned int event);
    void triggerEvent(unsigned int event, const Parcel& value);

    /* EXACT 34-slot primary vtable (slots 0..33) */
    virtual ~PluginApp();                                                                     /* 0, 1 */
    virtual bool start();                                                                     /* 2 */
    virtual bool stop();                                                                      /* 3 */
    virtual bool activate();                                                                  /* 4 */
    virtual bool deactivate();                                                                /* 5 */
    virtual bool init();                                                                      /* 6 */
    virtual bool finalize();                                                                  /* 7 */
    virtual void post(const Message&);                                                        /* 8 */
    virtual void post(const Message&, unsigned int);                                          /* 9 */
    virtual void post(Runnable*);                                                             /* 10 */
    virtual void post(Runnable*, unsigned int);                                               /* 11 */
    virtual bool getName() const;                                                             /* 12 */
    virtual bool getResourceFile(ResourceType::ResourceTypes) const;                          /* 13 */
    virtual bool getVersion(unsigned int&, unsigned int&, unsigned int&) const;               /* 14 */
    virtual bool getRhmiVersion(RHMIInterfaceVersion&) const;                                 /* 15 */
    virtual bool invokeCommand(unsigned int, const Parcel&);                                  /* 16 */
    virtual bool updateModel(unsigned int, const Parcel&, unsigned char);                     /* 17 */
    virtual bool handleEvent(unsigned int, unsigned int, const Parcel&);                      /* 18 */
    virtual bool invokeDataUpdate(unsigned int, const Parcel&);                               /* 19 */
    virtual bool requestDataValue(unsigned int);                                              /* 20 */
    virtual bool onError(unsigned int, const BasicString<char>&);                             /* 21 */
    virtual bool onInit();                                                                    /* 22 */
    virtual bool onFinalize();                                                                /* 23 */
    virtual bool getCapabilities(const std::string&);                                         /* 24 */
    virtual bool onCheckAppAvailable();                                                       /* 25 */
    virtual bool handleMessage(const Message&);                                               /* 26 */
    virtual bool invokeCommandWithMap(unsigned int, const Map<unsigned int, Variant>&);       /* 27 */
    virtual bool updateModelWithMap(unsigned int, const Map<unsigned int, Variant>&);         /* 28 */
    virtual bool handleEventWithMap(unsigned int, unsigned int, const Map<unsigned int, Variant>&); /* 29 */
    virtual bool invokeCDSUpdate(BasicString<char>&, BasicString<unsigned short>&);           /* 30 */
    virtual bool invokeVoiceStateChanged(unsigned short);                                     /* 31 */
    virtual bool invokeAppManagerUpdate(const BasicString<char>&);                            /* 32 */
    virtual bool invokeSdsEvent(unsigned int, const Map<unsigned int, Variant>&);             /* 33 */
};

} /* namespace bmw */

/* 24-byte C-linkage descriptor resolved via dlsym("pluginAppInfo") on NBT EVO. */
struct PluginAppInfo {
    unsigned int abiVersion;
    const char*  name;
    const char*  vendor;
    unsigned int ifaceVersion;
    bmw::PluginApp* (*create)(bmw::IDispatcher&, const char*,
                              const bmw::Bundle&, const bmw::Bundle&);
    void (*destroy)(bmw::PluginApp*);
};

#ifndef EVO_HOST_TEST
typedef char evo_plugin_app_info_must_be_24_bytes[sizeof(PluginAppInfo) == 24 ? 1 : -1];
typedef char evo_delegate_must_be_8_bytes[sizeof(bmw::Delegate<bool, const bmw::Parcel&>) == 8 ? 1 : -1];
typedef char evo_parcel_must_be_20_bytes[sizeof(bmw::Parcel) == 20 ? 1 : -1];
#endif

#endif /* NBTEVO_SDK_H */
