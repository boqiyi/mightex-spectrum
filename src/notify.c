#define COBJMACROS
#include <windows.h>
#include <roapi.h>
#include <winstring.h>
#include <shlobj.h>
#include <propsys.h>
#include <propkey.h>
#include <windows.ui.notifications.h>
#include "notify.h"
#include <wchar.h>

/* WinRT interface IDs from the Windows SDK IDL. */
static const GUID xml_document = {0xf7f3a506,0x1e87,0x42d6,{0xbc,0xfb,0xb8,0xc8,0x09,0xfa,0x54,0x94}};
static const GUID xml_document_io = {0x6cd0e74e,0xee65,0x4489,{0x9e,0xbf,0xca,0x43,0xe8,0x7b,0xa6,0x37}};
static const GUID toast_factory = {0x04124b20,0x82c6,0x4229,{0xb1,0x09,0xfd,0x9e,0xd4,0x66,0x2b,0x53}};
static const GUID toast_manager = {0x50ac103f,0xd235,0x4598,{0xbb,0xef,0x98,0xfe,0x4d,0x1a,0x3a,0xd4}};

typedef __x_ABI_CWindows_CData_CXml_CDom_CIXmlDocument XmlDocument;
typedef __x_ABI_CWindows_CData_CXml_CDom_CIXmlDocumentIO XmlIO;
typedef __x_ABI_CWindows_CUI_CNotifications_CIToastNotificationFactory ToastFactory;
typedef __x_ABI_CWindows_CUI_CNotifications_CIToastNotificationManagerStatics ToastManager;
typedef __x_ABI_CWindows_CUI_CNotifications_CIToastNotification Toast;
typedef __x_ABI_CWindows_CUI_CNotifications_CIToastNotifier ToastNotifier;

static const wchar_t app_id[] = L"Mightex.Spectrum.Workbench";
/* The shortcut stub enables notifications from the unpackaged desktop app.
   The toast has no activation action. */
static const GUID toast_stub = {0x7c07d48c, 0xd327, 0x4dc1, {0x93,0x17,0xee,0x98,0x0f,0xfc,0xad,0xcb}};

static HRESULT shortcut(void)
{
    wchar_t link[MAX_PATH], exe[1024];
    HRESULT hr = SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, SHGFP_TYPE_CURRENT, link);
    if (FAILED(hr) || wcscat_s(link, _countof(link), L"\\Mightex 光谱仪采集.lnk")) return E_FAIL;
    if (!GetModuleFileNameW(NULL, exe, _countof(exe))) return E_FAIL;
    IShellLinkW *shell = NULL;
    IPropertyStore *props = NULL;
    IPersistFile *persist = NULL;
    hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&shell);
    if (SUCCEEDED(hr)) hr = IShellLinkW_SetPath(shell, exe);
    if (SUCCEEDED(hr)) hr = IShellLinkW_QueryInterface(shell, &IID_IPropertyStore, (void **)&props);
    PROPVARIANT identity = {0}, stub = {0};
    identity.vt = VT_LPWSTR;
    identity.pwszVal = (PWSTR)app_id;
    stub.vt = VT_CLSID;
    stub.puuid = (GUID *)&toast_stub;
    if (SUCCEEDED(hr)) hr = IPropertyStore_SetValue(props, &PKEY_AppUserModel_ID, &identity);
    if (SUCCEEDED(hr)) hr = IPropertyStore_SetValue(props, &PKEY_AppUserModel_ToastActivatorCLSID, &stub);
    if (SUCCEEDED(hr)) hr = IPropertyStore_Commit(props);
    if (SUCCEEDED(hr)) hr = IShellLinkW_QueryInterface(shell, &IID_IPersistFile, (void **)&persist);
    if (SUCCEEDED(hr)) hr = IPersistFile_Save(persist, link, TRUE);
    if (persist) IPersistFile_Release(persist);
    if (props) IPropertyStore_Release(props);
    if (shell) IShellLinkW_Release(shell);
    return hr;
}

static HRESULT factory(const wchar_t *name, const IID *iid, void **result)
{
    HSTRING value = NULL;
    HRESULT hr = WindowsCreateString(name, (UINT32)wcslen(name), &value);
    if (SUCCEEDED(hr)) hr = RoGetActivationFactory(value, iid, result);
    WindowsDeleteString(value);
    return hr;
}

bool notify_fault(const wchar_t *message)
{
    HRESULT hr = RoInitialize(RO_INIT_SINGLETHREADED);
    if (FAILED(hr)) return false;
    static bool registered;
    if (!registered) registered = SUCCEEDED(shortcut());
    wchar_t escaped[1200] = L"", payload[1450];
    for (; *message; ++message) {
        const wchar_t *rep = *message == L'&' ? L"&amp;" : *message == L'<' ? L"&lt;" : *message == L'>' ? L"&gt;" : NULL;
        size_t length = wcslen(escaped);
        if (length + 6 >= _countof(escaped)) break;
        if (rep) wcscat_s(escaped, _countof(escaped), rep);
        else escaped[length] = *message;
    }
    swprintf_s(payload, _countof(payload),
        L"<toast><visual><binding template=\"ToastGeneric\"><text>光谱仪采集</text><text>%ls</text></binding></visual></toast>",
        escaped);
    HSTRING name = NULL, content = NULL, id = NULL;
    IInspectable *object = NULL;
    XmlDocument *doc = NULL;
    XmlIO *xml = NULL;
    ToastFactory *make = NULL;
    ToastManager *manager = NULL;
    ToastNotifier *notifier = NULL;
    Toast *toast = NULL;
    const wchar_t classname[] = L"Windows.Data.Xml.Dom.XmlDocument";
    hr = registered ? WindowsCreateString(classname, _countof(classname) - 1, &name) : E_FAIL;
    if (SUCCEEDED(hr)) hr = RoActivateInstance(name, &object);
    if (SUCCEEDED(hr)) hr = object->lpVtbl->QueryInterface(object,
        &xml_document, (void **)&doc);
    if (SUCCEEDED(hr)) hr = object->lpVtbl->QueryInterface(object,
        &xml_document_io, (void **)&xml);
    if (SUCCEEDED(hr)) hr = WindowsCreateString(payload, (UINT32)wcslen(payload), &content);
    if (SUCCEEDED(hr)) hr = xml->lpVtbl->LoadXml(xml, content);
    if (SUCCEEDED(hr)) hr = factory(L"Windows.UI.Notifications.ToastNotification",
        &toast_factory, (void **)&make);
    if (SUCCEEDED(hr)) hr = make->lpVtbl->CreateToastNotification(make, doc, &toast);
    if (SUCCEEDED(hr)) hr = factory(L"Windows.UI.Notifications.ToastNotificationManager",
        &toast_manager, (void **)&manager);
    if (SUCCEEDED(hr)) hr = WindowsCreateString(app_id, _countof(app_id) - 1, &id);
    if (SUCCEEDED(hr)) hr = manager->lpVtbl->CreateToastNotifierWithId(manager, id, &notifier);
    if (SUCCEEDED(hr)) hr = notifier->lpVtbl->Show(notifier, toast);
    if (notifier) notifier->lpVtbl->Release(notifier);
    if (manager) manager->lpVtbl->Release(manager);
    if (toast) toast->lpVtbl->Release(toast);
    if (make) make->lpVtbl->Release(make);
    if (xml) xml->lpVtbl->Release(xml);
    if (doc) doc->lpVtbl->Release(doc);
    if (object) object->lpVtbl->Release(object);
    WindowsDeleteString(id);
    WindowsDeleteString(content);
    WindowsDeleteString(name);
    RoUninitialize();
    return SUCCEEDED(hr);
}
