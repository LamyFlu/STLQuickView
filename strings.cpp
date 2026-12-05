#include "strings.h"
#include <windows.h>

// The text of both languages is compiled into the exe and the shell DLL (lang\*.rc). The
// "Language" setting picks one; automatic follows the Windows display language: Chinese gets
// Traditional Chinese, every other language gets English.
namespace lang {
namespace {
HMODULE Module() {
    HMODULE module{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&Module), &module);
    return module;
}

constexpr wchar_t SettingsKey[] = L"Software\\StlQuickView";
constexpr wchar_t Setting[] = L"Language";

// Read on every lookup (a registry read is cheap), so the Explorer preview, which lives in a
// long-running host process, follows a change made in the viewer. STLQV_LANGUAGE=en or zh
// overrides everything (for testing).
LANGID Language() {
    wchar_t forced[8]{};
    bool chinese;
    if (GetEnvironmentVariableW(L"STLQV_LANGUAGE", forced, ARRAYSIZE(forced))) {
        chinese = _wcsnicmp(forced, L"zh", 2) == 0;
    } else {
        const auto choice = Chosen();
        chinese = choice == TraditionalChinese ||
                  (choice == Automatic && PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE);
    }
    return LANGID(chinese ? MAKELANGID(LANG_CHINESE, SUBLANG_CHINESE_TRADITIONAL)
                          : MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US));
}

// String tables hold blocks of 16 counted strings; block n + 1 holds IDs 16n..16n+15.
std::wstring_view Find(unsigned id, LANGID language) {
    const HMODULE module = Module();
    const HRSRC info = FindResourceExW(module, RT_STRING, MAKEINTRESOURCEW(id / 16 + 1), language);
    if (!info) return {};
    const auto* entry = static_cast<const wchar_t*>(LockResource(LoadResource(module, info)));
    if (!entry) return {};
    for (unsigned i = 0; i < id % 16; ++i) entry += 1 + *entry;
    return {entry + 1, size_t(*entry)};
}
}

Choice Chosen() {
    DWORD value{}, size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, SettingsKey, Setting, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS ||
        value > TraditionalChinese)
        return Automatic;
    return Choice(value);
}

void Choose(Choice choice) {
    const DWORD value = choice;
    RegSetKeyValueW(HKEY_CURRENT_USER, SettingsKey, Setting, REG_DWORD, &value, sizeof(value));
}

std::wstring Text(unsigned id, std::initializer_list<std::wstring_view> args) {
    auto text = Find(id, Language());
    if (text.empty()) text = Find(id, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US));
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'{' && i + 2 < text.size() && text[i + 2] == L'}' && text[i + 1] >= L'0' &&
            size_t(text[i + 1] - L'0') < args.size()) {
            out += args.begin()[text[i + 1] - L'0'];
            i += 2;
        } else {
            out += text[i];
        }
    }
    return out;
}

std::string Utf8(unsigned id) {
    const auto text = Text(id);
    const int length = WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string out(size_t(length > 0 ? length : 0), '\0');
    if (length > 0) WideCharToMultiByte(CP_UTF8, 0, text.data(), int(text.size()), out.data(), length, nullptr, nullptr);
    return out;
}
}
