// Paths, folder reading, sorting and filtering (folder.h): the part with no UI, which the unit tests cover.
#include "folder.h"

#include <tlhelp32.h>

#include <algorithm>
#include <numeric>
#include <unordered_map>

namespace {

bool isSep(wchar_t c) { return c == L'\\' || c == L'/'; }
bool isDriveRoot(const std::wstring& p) { return p.size() == 3 && p[1] == L':' && p[2] == L'\\'; }
bool isUnc(const std::wstring& p) { return p.size() > 2 && p[0] == L'\\' && p[1] == L'\\'; }

bool equalNoCase(const wchar_t* a, int an, const wchar_t* b, int bn) {
    return CompareStringOrdinal(a, an, b, bn, TRUE) == CSTR_EQUAL;
}

// Relative to the current folder, with "." and ".." resolved; the path itself if Windows cannot.
std::wstring fullPath(const std::wstring& p) {
    // Most paths fit on the stack; a longer one gets the size Windows asks for (with its terminating zero), not 64 KB
    // for every path, which a drag of 10,000 files had to fill one by one.
    wchar_t small[MAX_PATH];
    DWORD n = GetFullPathNameW(p.c_str(), MAX_PATH, small, nullptr);
    if (n > 0 && n < MAX_PATH) return std::wstring(small, n);
    if (n == 0) return p;
    std::wstring buf(n, L'\0');
    DWORD m = GetFullPathNameW(p.c_str(), n, buf.data(), nullptr);
    return m > 0 && m < n ? buf.substr(0, m) : p;
}

bool isVerbatim(const std::wstring& p) {   // "\\?\..." or "\\.\..."
    return p.size() > 4 && isUnc(p) && (p[2] == L'?' || p[2] == L'.') && p[3] == L'\\';
}

bool isVerbatimUnc(const std::wstring& p) {   // "\\?\UNC\server\share..."
    return isVerbatim(p) && p.size() > 8 && equalNoCase(p.c_str() + 4, 4, L"UNC\\", 4);
}

// "\\?\C:\x" and "\\?\UNC\server\share" (or with "\\.\") the plain way, which is what the rest of the program takes
// apart and all the shell's commands understand. What has no plain way stays ("\\?\Volume{...}"), and so does a "\\?\"
// path with a name that ends in a period or a blank: the plain way would drop that end and name another item ("data.").
// Behind "\\.\" Windows drops it all the same, so there the plain way names the item Windows opens.
std::wstring plainPath(const std::wstring& p) {
    if (!isVerbatim(p)) return p;
    std::wstring plain = isVerbatimUnc(p) ? L"\\\\" + p.substr(8) : p.substr(4);
    if (p[2] == L'?' && losesNameEnd(plain)) return p;
    return isAbsolutePath(plain) || (plain.size() == 2 && plain[1] == L':') ? plain : p;
}

// Where the root of such a path ends, "\\?\" and the first name after it or the share after "\\?\UNC\": at the
// backslash after it, or npos when it has none.
size_t verbatimRoot(const std::wstring& p) {
    size_t root = p.find(L'\\', 4);
    if (root != std::wstring::npos && equalNoCase(p.c_str() + 4, int(root - 4), L"UNC", 3))
        for (int i = 0; i < 2 && root != std::wstring::npos; ++i) root = p.find(L'\\', root + 1);
    return root;
}

// "." and ".." in such a path, taken by name: Windows takes them so in a plain path only (GetFullPathName). Never
// above its root.
std::wstring withoutDots(const std::wstring& p) {
    size_t root = verbatimRoot(p);
    if (root == std::wstring::npos) return p;
    std::vector<std::wstring_view> names;
    for (size_t from = root + 1, end; from <= p.size(); from = end + 1) {
        end = std::min(p.find(L'\\', from), p.size());
        std::wstring_view name(p.data() + from, end - from);
        if (name == L"..") {
            if (!names.empty()) names.pop_back();
        } else if (!name.empty() && name != L".") {
            names.push_back(name);
        }
    }
    std::wstring out = p.substr(0, root + 1);
    for (size_t i = 0; i < names.size(); ++i) (out += i ? L"\\" : L"") += names[i];
    return out;
}

const wchar_t kBlanks[] = L" \t\r";   // "\r": a line of the notes, as their box gives them, ends in one

// Pointer to the extension inside name (".txt"), or to the terminating zero. As Windows finds one: none with a blank or
// a backslash after its period ("Mr. Smith"), or a program's name typed so would pass for a document (5.3).
const wchar_t* extPtr(const std::wstring& name) {
    size_t dot = name.find_last_of(L'.');
    bool none = dot == std::wstring::npos || name.find_first_of(L" \\", dot) != std::wstring::npos;
    return name.c_str() + (none ? name.size() : dot);
}

}  // namespace

std::wstring_view trimmed(std::wstring_view s, const wchar_t* blanks) {
    size_t from = s.find_first_not_of(blanks);
    return from == s.npos ? std::wstring_view() : s.substr(from, s.find_last_not_of(blanks) - from + 1);
}

// ---------------------------------------------------------------- paths

std::wstring joinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    // A name from the root ("\Windows", as typed): on the folder's own drive or share, as Explorer takes it.
    if (!name.empty() && isSep(name[0]) && !isUnc(name)) {
        // "C:\" or "\\server\share", and for a "\\?\" path its root with that front ("\\?\C:").
        std::wstring root = isVerbatim(dir) ? dir.substr(0, verbatimRoot(dir)) : dir;
        while (!parentPath(root).empty()) root = parentPath(root);
        if (isSep(root.back())) root.pop_back();
        return root + name;
    }
    std::wstring joined = isSep(dir.back()) ? dir + name : dir + L'\\' + name;
    return isVerbatim(dir) ? withoutDots(joined) : joined;   // "." and ".." go by name there, never past its root (5.3)
}

std::wstring parentPath(const std::wstring& path) {
    if (path.empty() || isDriveRoot(path)) return L"";
    size_t pos = path.find_last_of(L'\\');
    if (pos == std::wstring::npos) return L"";
    if (isUnc(path)) {
        // "\\server\share" is the top of a network path, and so is "\\?\UNC\server\share".
        size_t shareSep = path.find(L'\\', isVerbatimUnc(path) ? 8 : 2);
        if (shareSep == std::wstring::npos || pos <= shareSep) return L"";
    }
    // The plain way where there is one ("\\?\C:\data." is in C:\): the shell's commands take no "\\?\" path.
    std::wstring parent = plainPath(path.substr(0, pos));
    if (parent.size() == 2 && parent[1] == L':') parent += L'\\';
    return parent;
}

std::wstring leafName(const std::wstring& path) {
    if (path.empty() || isDriveRoot(path)) return path;
    size_t pos = path.find_last_of(L'\\');
    return pos == std::wstring::npos ? path : path.substr(pos + 1);
}

std::wstring displayName(const std::wstring& path) {
    return path.empty() ? L"This PC" : leafName(path);
}

std::wstring locationText(const std::wstring& path) {
    return path.empty() ? L"This PC" : path;
}

std::wstring childToward(std::wstring ancestor, std::wstring descendant) {
    // Without a "\\?\" front: "\\?\C:\data." is in C:\, where Up goes from it.
    for (std::wstring* p : {&ancestor, &descendant})
        if (isVerbatim(*p) && (*p)[2] == L'?') *p = isVerbatimUnc(*p) ? L"\\\\" + p->substr(8) : p->substr(4);
    if (ancestor.empty()) {
        if (descendant.size() >= 2 && descendant[1] == L':') return descendant.substr(0, 2) + L'\\';
        return L"";
    }
    std::wstring prefix = ancestor;
    if (!isSep(prefix.back())) prefix += L'\\';
    int n = int(prefix.size());
    if (descendant.size() <= prefix.size() || !equalNoCase(descendant.c_str(), n, prefix.c_str(), n))
        return L"";
    size_t end = descendant.find(L'\\', prefix.size());
    return descendant.substr(prefix.size(), end == std::wstring::npos ? std::wstring::npos : end - prefix.size());
}

bool samePath(const std::wstring& a, const std::wstring& b) {
    return equalNoCase(a.c_str(), int(a.size()), b.c_str(), int(b.size()));
}

bool isDirectory(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

bool isAbsolutePath(const std::wstring& path) {
    return (path.size() >= 3 && path[1] == L':' && path[2] == L'\\') || isUnc(path);
}

bool isRelativePath(const std::wstring& text) {
    if (text.empty() || isAbsolutePath(text)) return false;
    if (text[0] == L'.') return true;   // ".", ".\sub", "..\other", "..\"
    // Only the first word counts ("notepad a\b.txt" stays a command); a colon marks a web address ("https:\\x").
    size_t end = text.find_first_of(L" \t");   // npos when the text is one word
    return text.find(L'\\') < end && text.find(L':') >= end;
}

std::wstring normalizePath(std::wstring p) {
    p = std::wstring(trimmed(p, L" \t\""));   // blanks and quotes round it go
    if (p.empty() || equalNoCase(p.c_str(), -1, L"This PC", -1)) return L"";
    std::replace(p.begin(), p.end(), L'/', L'\\');
    p = plainPath(p);
    // "D:" is "D:\", and "D:work" is "D:\work": from the drive's root, as Explorer takes "D:". Windows would go from a
    // folder it keeps for each drive (on C:, Qoqdir's working folder, System32), and "D:work" would run as a command.
    if (p.size() >= 2 && p[1] == L':' && (p.size() == 2 || p[2] != L'\\')) p.insert(2, 1, L'\\');
    // Resolves "." and "..". GetFullPathName would also drop a name's end in a "\\?\" path ("data." would be "data")
    // and climb past its root. Without a name that ".." took away, the plain way may be there again.
    if (isAbsolutePath(p)) p = isVerbatim(p) ? plainPath(withoutDots(p)) : fullPath(p);
    while (p.size() > 3 && p.back() == L'\\') p.pop_back();
    if (p.size() >= 2 && p[1] == L':') p[0] = towupper(p[0]);
    return p;
}

bool losesNameEnd(const std::wstring& path) {
    for (size_t from = 0, end; from < path.size(); from = end + 1) {
        end = std::min(path.find(L'\\', from), path.size());
        std::wstring_view name(path.data() + from, end - from);
        if (name != L"." && name != L".." && !name.empty() && (name.back() == L'.' || name.back() == L' ')) return true;
    }
    return false;
}

std::wstring asNamed(const std::wstring& path) {
    if (isVerbatim(path) || !losesNameEnd(path)) return path;
    return isUnc(path) ? L"\\\\?\\UNC\\" + path.substr(2) : L"\\\\?\\" + path;
}

std::vector<std::wstring> deviceLikeNames(const std::wstring& path) {
    std::vector<std::wstring> found;
    if (isVerbatim(path) || path.starts_with(L"\\\\.\\")) return found;   // there each name is taken as it is
    size_t from = 0;   // a share's server and share are no names of files
    if (isUnc(path)) {
        size_t share = path.find(L'\\', 2);
        from = share == path.npos ? path.size() : std::min(path.find(L'\\', share + 1), path.size());
    }
    for (size_t end; from < path.size(); from = end + 1) {
        end = std::min(path.find(L'\\', from), path.size());
        std::wstring name = path.substr(from, end - from);
        if (name.empty() || name.find_first_of(L":/") != name.npos) continue;   // "C:", or a web link's: no file's
        // What comes before the first period, as Windows reads a device's name: "con" in "con.txt".
        std::wstring base = toLower(name.substr(0, name.find(L'.')));
        bool numbered = base.size() == 4 && (base.starts_with(L"com") || base.starts_with(L"lpt")) &&
                        ((base[3] >= L'0' && base[3] <= L'9') || base[3] == L'\u00B9' || base[3] == L'\u00B2' ||
                         base[3] == L'\u00B3');
        if (numbered || base == L"con" || base == L"prn" || base == L"aux" || base == L"nul" || base == L"conin$" ||
            base == L"conout$" || base == L"clock$")
            found.push_back(name);
    }
    return found;
}

// ---------------------------------------------------------------- typed text and the command line

std::wstring expandVars(const std::wstring& text) {
    std::wstring buf(32768, L'\0');
    DWORD n = ExpandEnvironmentStringsW(text.c_str(), buf.data(), DWORD(buf.size()));
    return n > 0 && n <= buf.size() ? std::wstring(buf.c_str()) : text;
}

std::wstring resolveArgument(const std::wstring& arg) {
    // Clean it first (quotes, spaces, "D:" -> "D:\", as in Explorer), then resolve against the working folder only
    // what is still relative, so a quoted "D:\" from cmd (it arrives as D:") is not taken as D:'s current folder.
    std::wstring a = normalizePath(arg);
    return a.empty() || isAbsolutePath(a) ? a : normalizePath(fullPath(a));
}

std::wstring parentProcessName() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return L"";
    DWORD me = GetCurrentProcessId(), parent = 0;
    std::wstring name;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    for (BOOL ok = Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
        if (e.th32ProcessID == me) parent = e.th32ParentProcessID;
    for (BOOL ok = parent && Process32FirstW(snap, &e); ok; ok = Process32NextW(snap, &e))
        if (e.th32ProcessID == parent) name = toLower(e.szExeFile);
    CloseHandle(snap);
    return name;
}

bool isPowerShellPrompt(std::wstring_view text) { return text.starts_with(L"PS ") && text.ends_with(L"> "); }

CommandLine parseCommandLine(const std::vector<std::wstring>& args) {
    CommandLine cmd;
    auto addFolder = [&](const std::wstring& text) {
        std::wstring folder = resolveArgument(text);
        // "" is This PC, which "This PC" names (5.10); blanks or quotes alone name no folder.
        bool named = !folder.empty() || !trimmed(text, L" \t\"").empty();
        bool known = std::any_of(cmd.folders.begin(), cmd.folders.end(), [&](auto& f) { return samePath(f, folder); });
        if (named && !known) cmd.folders.push_back(folder);   // each folder once
    };
    for (const std::wstring& arg : args) {
        if (arg.empty() || arg[0] != L'-') addFolder(arg);   // a plain folder
        else if (arg == L"--selftest") cmd.selfTest = true;
        else if (arg == L"-h" || arg == L"-?" || arg == L"--help") cmd.help = true;
        // All after "=" is the folder, even a name that starts with "-". "-t=" is short for "--tab=", but Windows
        // PowerShell takes "-t=" for a switch of its own: unquoted, it splits "-t=my.folder" at the dot and keeps
        // "-t=$HOME" as typed, so there the folder after "-t=" needs quotes (5.10).
        else if (arg.starts_with(L"--tab=") || arg.starts_with(L"-t=")) addFolder(arg.substr(arg.find(L'=') + 1));
        else cmd.error = L"Unknown option: " + arg;
        if (!cmd.error.empty()) break;
    }
    return cmd;
}

namespace {
// A text with no quote in it as one argument, in quotes. Backslashes before a quote escape it (as CommandLineToArgvW
// reads them), so the ones the text ends in are doubled: "D:\\" comes back as D:\, where "D:\" would end in a quote.
std::wstring quoted(const std::wstring& text) {
    std::wstring arg = L'"' + text;
    for (size_t i = text.size(); i > 0 && text[i - 1] == L'\\'; --i) arg += L'\\';
    return arg + L'"';
}
}  // namespace

std::wstring tabArgument(const std::wstring& folder) { return L"--tab=" + quoted(folder); }

std::vector<std::wstring> commandLineWords(const std::wstring& line) {
    std::vector<std::wstring> words;
    int count = 0;
    if (LPWSTR* list = CommandLineToArgvW(line.c_str(), &count)) {
        words.assign(list, list + count);
        LocalFree(list);
    }
    return words;
}

// ---------------------------------------------------------------- a command's codes

bool fitsCodePage(wchar_t c, UINT codePage) {
    char to[8];
    BOOL none = FALSE;   // no such character there at all: it arrives as "?", which is nothing's start or end
    return c < 128 || WideCharToMultiByte(codePage, 0, &c, 1, to, sizeof to, nullptr, &none) != 1 || none ||
           (to[0] & 0x80) || isalnum(static_cast<unsigned char>(to[0]));
}

bool hasUnseen(const std::wstring& text) {
    std::vector<WORD> types(text.size());
    GetStringTypeW(CT_CTYPE1, text.c_str(), int(text.size()), types.data());
    for (size_t i = 0; i < text.size(); ++i) {
        wchar_t c = text[i];   // Windows' table has the older ones that turn the writing round, not U+061C and U+2066 on
        if (((types[i] & C1_CNTRL) && c != L'\t') || c == 0x061C || (c >= 0x2066 && c <= 0x2069)) return true;
        // Nor fillers and joiners that show as nothing, variation selectors, and the tag letters and variation
        // selectors past U+FFFF (U+E0000 to U+E01EF: a pair from U+DB40).
        if (c == 0x034F || c == 0x115F || c == 0x1160 || c == 0x180E || c == 0x3164 || c == 0xFFA0 ||
            (c >= 0xFE00 && c <= 0xFE0F) ||
            (c == 0xDB40 && i + 1 < text.size() && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDDEF))
            return true;
    }
    return false;
}

std::wstring inRows(std::wstring_view text, size_t width) {
    std::wstring rows;
    for (size_t at = 0, n; at < text.size(); at += n) {
        n = std::min(width, text.size() - at);
        if (n > 1 && at + n < text.size() && IS_HIGH_SURROGATE(text[at + n - 1])) --n;   // a character's halves together
        (rows += at ? L"\n" : L"") += text.substr(at, n);
    }
    return rows;
}

std::vector<std::wstring> splitNotes(std::wstring_view text) {
    std::vector<std::wstring> notes;
    for (size_t from = 0, to; from <= text.size(); from = to + 1) {
        to = std::min(text.find(L'\f', from), text.size());
        notes.emplace_back(text.substr(from, to - from));
    }
    return notes;
}

std::wstring joinNotes(const std::vector<std::wstring>& notes) {
    std::wstring text;
    for (size_t i = 0; i < notes.size(); ++i) {
        std::wstring note = notes[i];
        std::replace(note.begin(), note.end(), L'\f', L' ');
        (text += i ? L"\f" : L"") += note;
    }
    return text;
}

int noteMark(std::wstring_view note) {
    // Red, orange, yellow, green, blue, purple, brown, black and white, as UTF-16 (the first seven are two halves).
    static constexpr std::wstring_view circles[] = {L"\xD83D\xDD34", L"\xD83D\xDFE0", L"\xD83D\xDFE1",
                                                     L"\xD83D\xDFE2", L"\xD83D\xDD35", L"\xD83D\xDFE3",
                                                     L"\xD83D\xDFE4", L"\x26AB",       L"\x26AA"};
    size_t from = note.find_first_not_of(L" \t\r\n");
    if (from == note.npos) return 0;
    for (size_t i = 0; i < std::size(circles); ++i)
        if (note.substr(from).starts_with(circles[i])) return int(i) + 1;
    return 0;
}

SortedLines sortLines(std::wstring_view text, size_t from, size_t to, bool descending) {
    to = std::min(to, text.size());
    SortedLines s{0, text.size(), {}};
    if (from < to) {   // whole lines, from the first one touched; one that the selection only reaches the start of is left
        s.from = from ? text.rfind(L'\r', from - 1) + 1 : 0;   // npos + 1: the first line
        s.to = text[to - 1] == L'\r' ? to - 1 : std::min(text.find(L'\r', to), text.size());
    }
    std::vector<std::wstring> lines;   // each ends in a zero, as StrCmpLogicalW takes them
    for (size_t at = s.from, end; at <= s.to; at = end + 1) {
        end = std::min(text.find(L'\r', at), s.to);
        lines.emplace_back(text.substr(at, end - at));
    }
    std::stable_sort(lines.begin(), lines.end(), [descending](const std::wstring& a, const std::wstring& b) {
        bool blankA = trimmed(a).empty(), blankB = trimmed(b).empty();
        if (blankA || blankB) return !blankA && blankB;
        int order = StrCmpLogicalW(a.c_str(), b.c_str());
        return descending ? order > 0 : order < 0;
    });
    for (size_t i = 0; i < lines.size(); ++i) (s.text += i ? L"\r" : L"") += lines[i];
    return s;
}

int shellOf(const std::wstring& program) {
    std::wstring name = toLower(program.substr(program.find_last_of(L"\\/") + 1)), ext = extensionOf(name);
    if (ext == L".exe" || ext == L".com") name.resize(name.size() - 4);
    if (name == L"bash" || name == L"sh" || name == L"wsl") return 2;
    bool script = ext == L".bat" || ext == L".cmd" || ext == L".ps1";
    return script || name == L"cmd" || name == L"powershell" || name == L"pwsh" || name == L"wt" ? 1 : 0;
}

namespace {

// How plain a value is to a shell (shellOf): 2 letters, digits and . _ - : alone, 1 with "\" and blanks among them too
// (a word with a blank gets quotes), 0 with more.
int plainness(const std::wstring& value) {
    int plain = 2;
    for (wchar_t c : value)
        plain = std::min(plain, IsCharAlphaNumericW(c) || wcschr(L"._-:", c) ? 2 : c == L'\\' || c == L' ' ? 1 : 0);
    return plain;
}

// The drive, share or home folder that a command's word names all of ("E:\", "E:", "E:/*", "E:\x\..", "//srv/share"),
// or "".
std::wstring wholeOf(const std::wstring& word, const std::wstring& home) {
    // As Windows reads it: "/" is "\", and ".." and the periods at its end are gone. "E:." and "E:*.*" are of E:\ too.
    std::wstring path = normalizePath(word);
    if (leafName(path).find_first_of(L"*?") != std::wstring::npos) path = parentPath(path);   // "E:\*.txt": of E:\ itself
    // A drive is a letter: "3:" is none. A server alone ("\\srv") is no share.
    bool letter = path.size() < 2 || path[1] != L':' || (towupper(path[0]) >= L'A' && towupper(path[0]) <= L'Z');
    bool server = isUnc(path) && path.find(L'\\', 2) == std::wstring::npos;
    return letter && !server && isAbsolutePath(path) && (parentPath(path).empty() || samePath(path, home)) ? path : L"";
}

// The word as a program that reads its command line in the code page gets it, where a character becomes one of ASCII's
// there (a full-width E becomes E). The others stay as they are, so a value starts where it did.
std::wstring inCodePage(std::wstring word, UINT codePage) {
    for (wchar_t& c : word) {
        char to[8];
        BOOL none = FALSE;
        if (WideCharToMultiByte(codePage, 0, &c, 1, to, sizeof to, nullptr, &none) == 1 && !none && !(to[0] & 0x80))
            c = wchar_t(to[0]);
    }
    return word;
}

// The code at `at`, its letter: a percent sign and one of f F n N b d %, which no letter or digit follows, so that a
// %NAME% of Windows' that it doesn't have ("%NVM_HOME%") stays as it is. 0 for none.
wchar_t codeAt(std::wstring_view text, size_t at) {
    if (text[at] != L'%' || at + 1 >= text.size() || !text[at + 1] || !wcschr(L"fFnNbd%", text[at + 1])) return 0;
    wchar_t next = at + 2 < text.size() ? text[at + 2] : 0;
    return text[at + 1] == L'%' || next >= 128 || !isalnum(next) ? text[at + 1] : 0;
}

}  // namespace

Filled fillCodes(const std::wstring& typed, const std::wstring& dir, const std::vector<std::wstring>& names,
                 const std::wstring& home, UINT codePage) {
    Filled f{{typed}};
    std::wstring_view line = trimmed(typed);
    wchar_t first = 0, selected = 0;   // the first code but %%, and the first that takes the selection
    bool any = false, each = false;    // any code; %f, %n or %b: a run for each selected item
    for (size_t at = 0; at < line.size(); ++at)
        if (wchar_t code = codeAt(line, at)) {
            any = true;
            if (code != L'%' && !first) first = code;
            if (code != L'%' && code != L'd' && !selected) selected = code;
            each = each || code == L'f' || code == L'n' || code == L'b';
            ++at;   // "%%f" is "%f", a percent sign and a letter
        }
    if (!any) return f;   // as typed
    std::wstring name = std::wstring(L"%") + first;
    if (first && dir.empty()) f.error = name + L" needs a folder: This PC is none";
    else if (selected && names.empty()) f.error = std::wstring(L"%") + selected + L" needs a selected item";
    if (!f.error.empty()) return f;
    // A selected item as a code gives it: its path, its name relative to the folder shown (where the line runs) and
    // never taken for an option, or that name without its extension.
    auto value = [&](wchar_t code, size_t i) {
        if (code == L'd') return dir;
        const std::wstring& item = names[i];
        if (code == L'f' || code == L'F') return joinPath(dir, item);
        size_t stem = item.size() - wcslen(extPtr(item));   // ".gitignore" is all name
        std::wstring given = code == L'b' && stem ? item.substr(0, stem) : item;
        return given.starts_with(L'-') ? L".\\" + given : given;
    };
    // A value's checks: how plain it is to a shell, and whether an older program would get a character of it as another
    // (a full-width quote as a plain one: the word would end there).
    auto check = [&](const std::wstring& v) {
        f.plain = std::min(f.plain, plainness(v));
        if (f.error.empty() && !std::all_of(v.begin(), v.end(), [&](wchar_t c) { return fitsCodePage(c, codePage); }))
            f.error = L"An older program would get a character of " + v.substr(0, 60) + L" as another";
    };
    f.runs.assign(each ? names.size() : 1, L"");
    for (size_t i = 0; i < f.runs.size() && f.error.empty(); ++i) {
        std::wstring& out = f.runs[i];
        // The words as Windows takes them: up to a blank, or all that one pair of quotes holds. Quotes anywhere else
        // are refused, and a quote after a backslash: where a word then ends is not the same to every program, and a
        // value could end up outside the quotes it was put in.
        for (size_t at = 0; f.error.empty() && (at = line.find_first_not_of(kBlanks, at)) != line.npos;) {
            bool wrapped = line[at] == L'"';
            size_t from = at + wrapped;
            size_t to = wrapped ? line.find(L'"', from) : std::min(line.find_first_of(kBlanks, at), line.size());
            std::wstring_view inside = line.substr(from, to == line.npos ? 0 : to - from);
            at = to == line.npos ? to : to + wrapped;
            bool split = wrapped ? at < line.size() && !wcschr(kBlanks, line[at]) : inside.find(L'"') != inside.npos;
            if (to == line.npos || split) {
                f.error = L"In a line with codes, quotes go round a whole word";
                break;
            }
            std::wstring word;
            std::vector<size_t> starts{0};   // where a value starts in it: a word may name all of a drive from there
            if (out.empty()) {
                // The program, as typed: never a code's to name.
                for (size_t k = 0; k < inside.size(); ++k)
                    if (wchar_t code = codeAt(inside, k)) {
                        if (code != L'%') f.error = L"The program can't come from a code";
                        ++k;
                    }
                word = inside;
            } else if (!wrapped && (inside == L"%F" || inside == L"%N")) {
                // All the selected items, each a word of its own.
                for (size_t k = 0; k < names.size(); ++k) {
                    std::wstring v = value(inside[1], k);
                    check(v);
                    if (f.whole.empty()) f.whole = wholeOf(inCodePage(v, codePage), home);
                    (out += L" ") += v.find_first_of(kBlanks) != v.npos ? quoted(v) : v;
                }
                continue;
            } else {
                bool root = false;   // a value that ends in "\" just went in: "%d\x" in E:\ is E:\x, one backslash
                for (size_t k = 0; k < inside.size(); ++k) {
                    wchar_t code = codeAt(inside, k);
                    if (!code) {
                        if (!root || inside[k] != L'\\') word += inside[k];
                        root = false;
                        continue;
                    }
                    ++k;
                    root = false;
                    if (code == L'%') {
                        word += L'%';
                    } else if (code == L'F' || code == L'N') {
                        f.error = std::wstring(L"%") + code + L" stands alone, as a word of its own";
                    } else {
                        std::wstring v = value(code, i);
                        check(v);
                        starts.push_back(word.size());
                        word += v;
                        root = v.ends_with(L'\\');
                    }
                }
                std::wstring older = inCodePage(word, codePage);   // as an older program gets it, and that first
                for (const std::wstring* w : {&older, &word})
                    for (size_t start : starts)
                        if (f.whole.empty() && starts.size() > 1) f.whole = wholeOf(w->substr(start), home);
            }
            (out += out.empty() ? L"" : L" ") += wrapped || word.find_first_of(kBlanks) != word.npos ? quoted(word) : word;
        }
        if (out.size() > 32000) f.error = L"Too long for Windows: " + name + L" has too many items";   // its limit is 32,767
    }
    if (!f.error.empty()) f.runs = {typed};
    f.used = f.error.empty();
    return f;
}

// ---------------------------------------------------------------- reading a folder

std::vector<std::wstring> driveRoots() {
    std::vector<std::wstring> roots;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i)
        if (mask & (1u << i)) roots.push_back(std::wstring(1, wchar_t(L'A' + i)) + L":\\");
    return roots;
}

namespace {
struct FindCloser {
    void operator()(HANDLE h) const { FindClose(h); }
};

void listDrives(Listing& r) {
    for (std::wstring& root : driveRoots()) {
        Item it;
        it.name = std::move(root);
        it.attrs = FILE_ATTRIBUTE_DIRECTORY;
        std::wstring type;
        if (auto sfi = fileInfo(it.name, 0, SHGFI_DISPLAYNAME | SHGFI_TYPENAME | SHGFI_SYSICONINDEX | SHGFI_SMALLICON)) {
            if (sfi->szDisplayName[0]) it.label = std::make_shared<const std::wstring>(sfi->szDisplayName);
            type = sfi->szTypeName;
            it.icon = sfi->iIcon;
        }
        ULARGE_INTEGER freeBytes{}, total{};
        // Free bytes available to the caller (respecting a quota), as Explorer shows.
        if (GetDiskFreeSpaceExW(it.name.c_str(), &freeBytes, &total, nullptr))
            type += L"  \u00b7  " + byteSize(freeBytes.QuadPart) + L" free of " + byteSize(total.QuadPart);
        if (!type.empty()) it.type = std::make_shared<const std::wstring>(std::move(type));
        r.items.push_back(std::move(it));
    }
}
}  // namespace

Listing listFolder(const std::wstring& path, bool showHidden, const std::function<bool()>& stop) {
    Listing r;
    r.path = path;
    if (path.empty()) {
        listDrives(r);
        return r;
    }
    r.written = folderWritten(path);   // before the read: a change during it then shows as a newer time
    const std::wstring named = asNamed(path);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW(joinPath(named, L"*").c_str(), FindExInfoBasic, &fd,
                                FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        r.error = GetLastError();
        // An empty drive root has no "." entry, so "not found" just means empty.
        if (r.error == ERROR_FILE_NOT_FOUND && isDirectory(named)) r.error = 0;
        DWORD attrs = r.error ? GetFileAttributesW(named.c_str()) : INVALID_FILE_ATTRIBUTES;
        r.isFile = attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
        return r;
    }
    std::unique_ptr<std::remove_pointer_t<HANDLE>, FindCloser> owned(h);   // closed on every return below
    size_t seen = 0;
    do {
        if (stop && ++seen % 256 == 0 && stop()) return Listing{path, {}, ERROR_OPERATION_ABORTED};
        const wchar_t* n = fd.cFileName;
        if (n[0] == L'.' && (n[1] == 0 || (n[1] == L'.' && n[2] == 0))) continue;
        if (!showHidden && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) continue;
        Item it;
        it.name = n;
        it.attrs = fd.dwFileAttributes;
        it.modified = fd.ftLastWriteTime;
        it.size = (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        r.items.push_back(std::move(it));
    } while (FindNextFileW(h, &fd));
    DWORD end = GetLastError();   // ERROR_NO_MORE_FILES, or why the read broke off (e.g. the network went)
    if (end != ERROR_NO_MORE_FILES) return Listing{path, {}, end};   // never half a folder as all of it
    // Grown by doubling, the vector has room for up to twice its items, kept while the folder is shown: 0.7 MB for
    // 10,000. Moving them to a block their size takes well under a millisecond.
    r.items.shrink_to_fit();
    return r;
}

Listing listTabFolder(const std::wstring& path, bool showHidden, const std::function<bool()>& stop) {
    Listing read = listFolder(path, showHidden, stop);
    if (!read.isFile || parentPath(path).empty()) return read;
    Listing folder = listFolder(parentPath(path), showHidden, stop);
    folder.file = leafName(path);
    return folder;
}

FILETIME folderWritten(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA data{};
    GetFileAttributesExW(asNamed(path).c_str(), GetFileExInfoStandard, &data);   // leaves the zeros if it fails
    return data.ftLastWriteTime;
}

// ---------------------------------------------------------------- sorting and filtering

namespace {
// A string's sort key: comparing two keys byte by byte orders them exactly as StrCmpLogicalW (Explorer) does,
// checked on every pair of 1,500 tricky names, without asking Windows again for each of the ~130,000
// comparisons a 10,000-file sort makes.
std::string sortKey(const std::wstring& s) {
    constexpr DWORD flags = LCMAP_SORTKEY | NORM_IGNORECASE | SORT_DIGITSASNUMBERS;
    auto map = [&](void* to, int bytes) {   // with LCMAP_SORTKEY the sizes count bytes
        return LCMapStringEx(LOCALE_NAME_USER_DEFAULT, flags, s.c_str(), int(s.size()), static_cast<LPWSTR>(to), bytes,
                             nullptr, nullptr, 0);
    };
    // First into a buffer on the stack, which holds most names' keys: asking Windows for the size first costs as much
    // as the key itself.
    wchar_t small[256];
    if (int n = map(small, int(sizeof small)); n > 0)
        return std::string(reinterpret_cast<const char*>(small), size_t(n));
    int n = std::max(map(nullptr, 0), 0);
    std::string key(size_t(n), '\0');
    if (n > 0) map(key.data(), n);
    return key;
}
}  // namespace

void sortItems(std::vector<Item>& items, SortKey key, bool ascending) {
    // Sorts the items' numbers, then moves each item once. Sort keys are made on first use and kept: a date or
    // size sort needs the names only for ties.
    std::vector<std::string> names(items.size());
    auto keyOf = [](std::vector<std::string>& keys, size_t i, const std::wstring& text) -> const std::string& {
        if (keys[i].empty()) keys[i] = sortKey(text);
        return keys[i];
    };
    // The type names' keys, one per type (a folder holds few), and the one each item has.
    std::vector<std::string> typeKeys;
    std::vector<size_t> typeOf;
    if (key == SortKey::Type) {
        std::unordered_map<std::wstring, size_t> seen;
        for (const Item& it : items) {
            auto [at, fresh] = seen.try_emplace(it.typeText(), typeKeys.size());
            if (fresh) typeKeys.push_back(sortKey(it.typeText()));
            typeOf.push_back(at->second);
        }
    }
    std::vector<size_t> order(items.size());
    std::iota(order.begin(), order.end(), size_t(0));
    std::stable_sort(order.begin(), order.end(), [&](size_t i, size_t j) {
        const Item &a = items[i], &b = items[j];
        if (a.isDir() != b.isDir()) return a.isDir();
        int c = 0;
        switch (key) {
        case SortKey::Modified: c = CompareFileTime(&a.modified, &b.modified); break;
        case SortKey::Size: c = a.size < b.size ? -1 : (a.size > b.size ? 1 : 0); break;
        case SortKey::Type:   // by the type name shown in the list when known, else by extension
            if (!a.type || !b.type)
                c = CompareStringOrdinal(extPtr(a.name), -1, extPtr(b.name), -1, TRUE) - CSTR_EQUAL;
            else if (typeOf[i] != typeOf[j])   // the same type needs no comparing
                c = typeKeys[typeOf[i]].compare(typeKeys[typeOf[j]]);
            break;
        case SortKey::Name: break;
        }
        if (c == 0) c = keyOf(names, i, a.name).compare(keyOf(names, j, b.name));
        return ascending ? c < 0 : c > 0;
    });
    std::vector<Item> sorted;
    sorted.reserve(items.size());
    for (size_t i : order) sorted.push_back(std::move(items[i]));
    items = std::move(sorted);
}

namespace {
// '*' is any run of characters and '?' any one, both strings in lower case. On a mismatch only the last star takes
// one more character, so a name takes at most (name x pattern) steps. Windows' PathMatchSpecW tries every way of
// splitting the name between the stars (8.8 s for "*a*a*a*a*a*a*a*b" on a 40-letter name), and under a double-byte
// code page it misreads Chinese letters.
bool wildcardMatch(std::wstring_view name, std::wstring_view pattern) {
    size_t n = 0, p = 0, star = pattern.npos, mark = 0;
    while (n < name.size()) {
        if (p < pattern.size() && (pattern[p] == L'?' || pattern[p] == name[n])) {
            // '?' takes a whole character, which an emoji's two UTF-16 units are.
            bool pair = pattern[p] == L'?' && n + 1 < name.size() && IS_SURROGATE_PAIR(name[n], name[n + 1]);
            n += pair ? 2 : 1;
            ++p;
        }
        else if (p < pattern.size() && pattern[p] == L'*') { star = p++; mark = n; }
        else if (star != pattern.npos) { p = star + 1; n = ++mark; }
        else return false;
    }
    while (p < pattern.size() && pattern[p] == L'*') ++p;
    return p == pattern.size();
}
}  // namespace

ItemFilter::ItemFilter(const std::wstring& text) : text_(text) {
    if (text.find_first_of(L"*?") == std::wstring::npos) return;
    std::wstring lower = toLower(text) + L';';
    for (size_t at = 0, end; (end = lower.find(L';', at)) != std::wstring::npos; at = end + 1) {
        // Spaces round a pattern ("*.jpg ; *.png") are no part of it: no name ends in one.
        patterns_.emplace_back(trimmed(std::wstring_view(lower).substr(at, end - at), L" "));
    }
}

bool ItemFilter::matches(const Item& item) {
    if (text_.empty()) return true;
    if (patterns_.empty()) return StrStrIW(item.shown().c_str(), text_.c_str()) != nullptr;
    name_ = item.shown();
    name_ = toLower(std::move(name_));
    auto matches = [&](const std::wstring& pattern) { return wildcardMatch(name_, pattern); };
    return std::any_of(patterns_.begin(), patterns_.end(), matches);
}

int rowAfterDeleting(const std::vector<int>& rows, int count) {
    if (rows.empty()) return -1;
    int next = rows.front();
    for (int row : rows) {   // past the block of selected rows that starts at the first one
        if (row != next) break;
        ++next;
    }
    return next < count ? next : rows.front() - 1;   // nothing after them: the one before, or -1
}

// ---------------------------------------------------------------- text

std::optional<SHFILEINFOW> fileInfo(const std::wstring& path, DWORD attrs, UINT flags) {
    SHFILEINFOW sfi{};
    if (!SHGetFileInfoW(path.c_str(), attrs, &sfi, sizeof sfi, flags)) return std::nullopt;
    return sfi;
}

std::string toUtf8(const std::wstring& text) {
    int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), int(text.size()), nullptr, 0, nullptr, nullptr);
    std::string utf8(size_t(std::max(n, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), int(text.size()), utf8.data(), n, nullptr, nullptr);
    return utf8;
}

std::wstring toLower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), DWORD(s.size()));
    return s;
}

std::wstring extensionOf(const std::wstring& name) {
    return toLower(extPtr(name));
}

bool isShortcut(const std::wstring& name) {
    std::wstring ext = extensionOf(name);
    return ext == L".lnk" || ext == L".url";
}

std::wstring formatSize(uint64_t bytes) {
    wchar_t buf[64];
    return StrFormatKBSizeW(static_cast<LONGLONG>(bytes), buf, 64) ? buf : L"";
}

std::wstring byteSize(uint64_t bytes) {
    wchar_t buf[64];
    return StrFormatByteSizeW(static_cast<LONGLONG>(bytes), buf, 64) ? buf : L"";
}

std::wstring formatTime(const FILETIME& ft) {
    if (ft.dwLowDateTime == 0 && ft.dwHighDateTime == 0) return L"";
    SYSTEMTIME utc, local;
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
        return L"";
    wchar_t d[64] = {}, t[64] = {};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &local, nullptr, d, 64, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &local, nullptr, t, 64);
    return std::wstring(d) + L"  " + t;
}

std::wstring errorText(DWORD error) {
    wchar_t buf[512] = {};
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, buf, 512, nullptr);
    std::wstring s = buf;
    while (!s.empty() && (s.back() == L'\n' || s.back() == L'\r' || s.back() == L' ')) s.pop_back();
    return s.empty() ? L"Error " + digits(error) : s;
}

std::map<std::wstring, std::wstring> parseIniSection(std::wstring_view text) {
    std::map<std::wstring, std::wstring> values;
    for (size_t at = 0; at < text.size();) {
        size_t end = std::min(text.find(L'\0', at), text.size());
        std::wstring_view line = text.substr(at, end - at);
        at = end + 1;
        size_t eq = line.find(L'=');
        if (eq == line.npos) continue;
        std::wstring_view value = trimmed(line.substr(eq + 1));
        if (value.size() >= 2 && (value[0] == L'"' || value[0] == L'\'') && value.back() == value[0])
            value = value.substr(1, value.size() - 2);
        values.emplace(toLower(std::wstring(trimmed(line.substr(0, eq)))), value);
    }
    return values;
}

std::wstring iniText(std::string_view bytes) {
    UINT page = bytes.starts_with("\xEF\xBB\xBF") ? CP_UTF8 : CP_ACP;
    if (page == CP_UTF8) bytes.remove_prefix(3);
    int count = MultiByteToWideChar(page, 0, bytes.data(), int(bytes.size()), nullptr, 0);
    std::wstring text(size_t(std::max(count, 0)), L'\0');
    MultiByteToWideChar(page, 0, bytes.data(), int(bytes.size()), text.data(), count);
    return text;
}

// ---------------------------------------------------------------- drops

DWORD dropKeys(DWORD keys, DWORD allowed) {
    DWORD deliberate = MK_RBUTTON | MK_SHIFT | MK_CONTROL | MK_ALT;   // a key or button that says what to do
    bool plain = (keys & MK_LBUTTON) && !(keys & deliberate);
    return plain && (allowed & DROPEFFECT_MOVE) ? (keys & ~DWORD(MK_LBUTTON)) | MK_RBUTTON : keys;
}

std::optional<DropBack> dropBack(const std::wstring& dir, const std::vector<std::wstring>& dragged) {
    for (const std::wstring& path : dragged) {
        if (path.empty()) continue;   // This PC carries nothing a folder holds
        if (samePath(dir, parentPath(path))) return DropBack::source;
        if (samePath(dir, path) || !childToward(path, dir).empty()) return DropBack::itself;
    }
    return std::nullopt;
}
