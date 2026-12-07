// Tests for the path and folder rules. Run: build\unit_tests.exe (ctest --test-dir build runs the self-test too).
#include "crashlog.h"
#include "folder.h"

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <map>
#include <random>
#include <vector>

static int failures = 0;

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        auto a_ = (actual);                                                                      \
        auto e_ = (expected);                                                                    \
        if (!(a_ == e_)) {                                                                       \
            ++failures;                                                                          \
            fwprintf(stderr, L"FAIL line %d: %hs\n  got      [%ls]\n  expected [%ls]\n", __LINE__, \
                     #actual, std::wstring(a_).c_str(), std::wstring(e_).c_str());               \
        }                                                                                        \
    } while (0)

#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            ++failures;                                                 \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond);     \
        }                                                               \
    } while (0)

static Item file(const wchar_t* name, uint64_t size = 0, bool dir = false) {
    Item it;
    it.name = name;
    it.size = size;
    it.attrs = dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    return it;
}

static Item dated(const wchar_t* name, uint64_t time) {   // a file with a last-write time
    Item it = file(name);
    it.modified = {DWORD(time), DWORD(time >> 32)};
    return it;
}

static std::wstring names(const std::vector<Item>& items) {
    std::wstring s;
    for (const auto& it : items) s += (s.empty() ? L"" : L",") + it.name;
    return s;
}

// Runs this program again with one argument and TEMP moved to `temp` (the child inherits it); its exit code, or -1.
static int runSelf(const wchar_t* arg, const std::wstring& temp) {
    std::wstring cmd = L"\"" + exePath() + L"\" " + arg;
    SetEnvironmentVariableW(L"TEMP", temp.c_str());
    SetEnvironmentVariableW(L"TMP", temp.c_str());
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return -1;
    if (WaitForSingleObject(pi.hProcess, 10000) == WAIT_TIMEOUT) TerminateProcess(pi.hProcess, 1);   // hung: not left
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return int(code);
}

static std::string readFile(const std::wstring& path) {
    std::string text;
    if (FILE* f = _wfopen(path.c_str(), L"rb")) {
        char buf[4096];
        for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
        fclose(f);
    }
    return text;
}

int main(int argc, char** argv) {
    // The crash-log test below: a library error that would throw, which ends the program as an exception nothing
    // catches did (it is built without exceptions): std::map::at with a key that isn't there.
    if (argc > 1 && strcmp(argv[1], "--throw") == 0) {
        installCrashLog();
        return std::map<int, int>{}.at(1);
    }
    if (argc > 1 && strcmp(argv[1], "--throw-in-thread") == 0) {   // the same on a thread of its own
        installCrashLog();
        HANDLE t = CreateThread(nullptr, 0, [](void*) { return DWORD(std::map<int, int>{}.at(1)); }, nullptr, 0, nullptr);
        WaitForSingleObject(t, INFINITE);
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "--overflow") == 0) {   // the same for a signed int that overflows
        installCrashLog();
        volatile int big = INT_MAX;
        return big + argc;
    }
    if (argc > 1 && strcmp(argv[1], "--bad-index") == 0) {   // and for a vector read past its end
        installCrashLog();
        std::vector<int> v(1);
        volatile size_t at = 1;
        return v[at];
    }
    if (argc > 1 && strcmp(argv[1], "--parent") == 0) {   // the parent-process test below: started by this program
        return parentProcessName() == toLower(leafName(exePath())) ? 0 : 5;
    }
    // parentPath
    CHECK_EQ(parentPath(L"C:\\Users\\me"), L"C:\\Users");
    CHECK_EQ(parentPath(L"C:\\Users"), L"C:\\");
    CHECK_EQ(parentPath(L"C:\\"), L"");
    CHECK_EQ(parentPath(L""), L"");
    CHECK_EQ(parentPath(L"\\\\server\\share\\dir"), L"\\\\server\\share");
    CHECK_EQ(parentPath(L"\\\\server\\share"), L"");
    CHECK_EQ(parentPath(L"\\\\server"), L"");
    // A share is the top behind "\\?\UNC\" too, which stays in front of a name the plain way would change (5.3).
    CHECK_EQ(parentPath(L"\\\\?\\UNC\\srv\\share"), L"");
    CHECK_EQ(parentPath(L"\\\\?\\UNC\\srv"), L"");
    // Up from one goes the plain way where there is one, the way the shell's commands take.
    CHECK_EQ(parentPath(L"\\\\?\\C:\\data."), L"C:\\");
    CHECK_EQ(parentPath(L"\\\\?\\C:\\a\\data."), L"C:\\a");
    CHECK_EQ(parentPath(L"\\\\?\\UNC\\srv\\share\\data."), L"\\\\srv\\share");
    CHECK_EQ(parentPath(L"\\\\?\\C:\\data.\\x"), L"\\\\?\\C:\\data.");   // no plain way there

    // joinPath / leafName / displayName
    CHECK_EQ(joinPath(L"C:\\", L"a"), L"C:\\a");
    CHECK_EQ(joinPath(L"C:\\a", L"b"), L"C:\\a\\b");
    CHECK_EQ(joinPath(L"", L"D:\\"), L"D:\\");
    // A name from the root, as typed ("\Windows"): on the folder's own drive or share, as Explorer takes it (5.3).
    CHECK_EQ(joinPath(L"C:\\x\\y", L"\\Windows"), L"C:\\Windows");
    CHECK_EQ(joinPath(L"C:\\", L"\\Windows"), L"C:\\Windows");
    CHECK_EQ(joinPath(L"C:\\x", L"\\"), L"C:\\");
    CHECK_EQ(joinPath(L"\\\\server\\share\\dir", L"\\x"), L"\\\\server\\share\\x");
    CHECK_EQ(joinPath(L"\\\\server\\share", L"\\x"), L"\\\\server\\share\\x");
    CHECK_EQ(joinPath(L"\\\\server", L"\\x"), L"\\\\server\\x");   // a server alone too
    CHECK_EQ(joinPath(L"\\\\?\\UNC\\srv\\share\\data.", L"\\x"), L"\\\\?\\UNC\\srv\\share\\x");   // "\\?\UNC\" too
    // A path with no plain way to write it ("\\?\Volume{...}"): "." and ".." in what is joined to it count by name,
    // as in a plain path, where GetFullPathName takes them away.
    CHECK_EQ(joinPath(L"\\\\?\\Volume{0}\\a", L"..\\b"), L"\\\\?\\Volume{0}\\b");
    CHECK_EQ(joinPath(L"\\\\?\\Volume{0}\\a", L".\\b\\."), L"\\\\?\\Volume{0}\\a\\b");
    CHECK_EQ(joinPath(L"\\\\?\\Volume{0}\\a", L"..\\..\\.."), L"\\\\?\\Volume{0}\\");
    CHECK_EQ(joinPath(L"\\\\?\\UNC\\srv\\share\\a", L"..\\.."), L"\\\\?\\UNC\\srv\\share\\");
    CHECK_EQ(leafName(L"C:\\a\\b"), L"b");
    CHECK_EQ(leafName(L"C:\\"), L"C:\\");
    CHECK_EQ(leafName(L"\\\\server\\share"), L"share");
    CHECK_EQ(leafName(L"\\\\?\\Volume{0}"), L"Volume{0}");
    CHECK_EQ(displayName(L""), L"This PC");

    // normalizePath
    CHECK_EQ(normalizePath(L"  \"c:/Windows/\"  "), L"C:\\Windows");
    CHECK_EQ(normalizePath(L"d:"), L"D:\\");
    // So is what follows a drive's colon with no backslash: from the drive's root, never from a folder Windows keeps
    // for that drive (5.3).
    CHECK_EQ(normalizePath(L"d:work"), L"D:\\work");
    CHECK_EQ(normalizePath(L"C:sub/x"), L"C:\\sub\\x");
    CHECK_EQ(normalizePath(L"C:.."), L"C:\\");
    CHECK_EQ(normalizePath(L"C:\\a\\..\\b"), L"C:\\b");
    CHECK_EQ(normalizePath(L"This PC"), L"");
    CHECK_EQ(normalizePath(L"   "), L"");
    wchar_t cwd[MAX_PATH];
    GetCurrentDirectoryW(MAX_PATH, cwd);
    CHECK_EQ(resolveArgument(L"."), normalizePath(cwd));   // "qoqdir ." from a terminal
    CHECK_EQ(resolveArgument(L"C:\\Windows\\"), L"C:\\Windows");
    CHECK_EQ(resolveArgument(L"C:"), L"C:\\");   // a drive alone is its root, as in Explorer
    CHECK_EQ(resolveArgument(L"C:Windows"), L"C:\\Windows");   // and so is it before a name
    CHECK_EQ(normalizePath(L"\\\\server\\share\\"), L"\\\\server\\share");
    // "\\?\" and "\\.\" are other ways to write a path, and the rest of the program takes the plain way apart.
    CHECK_EQ(normalizePath(L"\\\\?\\c:\\Windows\\"), L"C:\\Windows");
    CHECK_EQ(normalizePath(L"\\\\?\\C:"), L"C:\\");
    CHECK_EQ(normalizePath(L"\\\\.\\C:\\a\\..\\b"), L"C:\\b");
    CHECK_EQ(normalizePath(L"\\\\?\\UNC\\server\\share\\dir"), L"\\\\server\\share\\dir");
    CHECK_EQ(normalizePath(L"//?/unc/server/share/"), L"\\\\server\\share");
    CHECK_EQ(normalizePath(L"\\\\?\\Volume{0}\\dir"), L"\\\\?\\Volume{0}\\dir");   // no plain way to write it
    // Nor for a name that ends in a period or a blank: written the plain way, Windows would drop that end and name
    // another item ("data").
    CHECK_EQ(normalizePath(L"\\\\?\\C:\\data."), L"\\\\?\\C:\\data.");
    CHECK_EQ(normalizePath(L"\\\\?\\C:\\a \\b"), L"\\\\?\\C:\\a \\b");
    CHECK_EQ(normalizePath(L"\\\\?\\C:\\data.\\.."), L"C:\\");   // that name gone, the plain way again
    // Behind "\\.\" too, "." and ".." go by name, typed alone or in a tab there.
    CHECK_EQ(normalizePath(L"\\\\.\\Volume{0}\\a\\.."), L"\\\\.\\Volume{0}");
    CHECK_EQ(normalizePath(joinPath(L"\\\\.\\Volume{0}\\a", L"..\\b")), L"\\\\.\\Volume{0}\\b");
    // A closing period stays only behind "\\?\": behind "\\.\" Windows drops it too, so the plain way is the same.
    CHECK_EQ(normalizePath(L"\\\\.\\C:\\x\\data."), L"C:\\x\\data");
    // Such a name anywhere in a path, whose end the plain way would lose (5.4); "." and ".." are no such names.
    CHECK(losesNameEnd(L"C:\\x\\data.") && losesNameEnd(L"C:\\data.\\x") && losesNameEnd(L"C:\\x\\data "));
    CHECK(losesNameEnd(L"report.") && !losesNameEnd(L"report.txt") && !losesNameEnd(L"C:\\x\\..\\.\\y"));
    CHECK(!losesNameEnd(L"C:\\") && !losesNameEnd(L"\\\\server\\share\\") && !losesNameEnd(L""));
    // A path with such a name goes as named, with "\\?\" in front; one without stays as it is.
    CHECK_EQ(asNamed(L"C:\\x\\data."), L"\\\\?\\C:\\x\\data.");
    CHECK_EQ(asNamed(L"\\\\srv\\share\\data."), L"\\\\?\\UNC\\srv\\share\\data.");
    CHECK_EQ(asNamed(L"C:\\x\\data"), L"C:\\x\\data");
    CHECK_EQ(asNamed(L"\\\\?\\C:\\x\\data."), L"\\\\?\\C:\\x\\data.");
    // So a name typed in such a folder, or "." there, keeps its period, which GetFullPathName would drop (5.3, 5.4).
    CHECK_EQ(normalizePath(asNamed(joinPath(L"C:\\x\\data.", L"logs"))), L"\\\\?\\C:\\x\\data.\\logs");
    CHECK_EQ(normalizePath(asNamed(joinPath(L"C:\\x\\data.", L"."))), L"\\\\?\\C:\\x\\data.");
    CHECK_EQ(normalizePath(asNamed(joinPath(L"C:\\x\\data.", L"..\\y"))), L"C:\\x\\y");
    CHECK_EQ(normalizePath(asNamed(joinPath(L"C:\\x", L"data."))), L"\\\\?\\C:\\x\\data.");
    CHECK_EQ(normalizePath(asNamed(joinPath(L"C:\\x", L"sub\\.."))), L"C:\\x");
    // Names that some Windows take for a device's, anywhere in a path, with an extension too (which of them this
    // Windows takes is its shell's to say: the self-test checks that); a share's server and share are no file names.
    using Names = std::vector<std::wstring>;
    CHECK(deviceLikeNames(L"C:\\x\\CON") == Names{L"CON"});
    CHECK(deviceLikeNames(L"C:\\com1\\y\\COM0") == (Names{L"com1", L"COM0"}));
    CHECK(deviceLikeNames(L"nul") == Names{L"nul"});
    CHECK(deviceLikeNames(L"C:\\x\\aux.log") == Names{L"aux.log"});
    CHECK(deviceLikeNames(L"\\\\srv\\share\\x\\LPT1") == Names{L"LPT1"});
    CHECK(deviceLikeNames(L"\\\\con\\nul").empty());
    CHECK(deviceLikeNames(L"C:\\x\\CONx").empty() && deviceLikeNames(L"C:\\x\\COM10").empty());
    CHECK(deviceLikeNames(L"C:\\x\\data.").empty() && deviceLikeNames(L"C:\\x\\console.txt").empty());
    CHECK(deviceLikeNames(L"\\\\?\\C:\\x\\CON").empty() && deviceLikeNames(L"\\\\.\\C:\\x").empty());
    CHECK(deviceLikeNames(L"https://example.com/nul").empty() && deviceLikeNames(L"").empty());
    {   // A long path too: with its front it could be listed, but no command of the shell's would work on it.
        std::wstring deep = L"C:\\" + std::wstring(300, L'a');
        CHECK_EQ(normalizePath(L"\\\\?\\" + deep), deep);
    }
    {
        wchar_t windir[MAX_PATH];
        GetEnvironmentVariableW(L"SystemRoot", windir, MAX_PATH);
        CHECK(samePath(normalizePath(expandVars(L"%SystemRoot%")), windir));
    }
    // A folder may really be named "%TEMP%": only typed text has its variables expanded (5.3).
    CHECK_EQ(normalizePath(L"C:\\a\\%TEMP%\\.\\sub"), L"C:\\a\\%TEMP%\\sub");
    CHECK_EQ(resolveArgument(L"C:\\a\\%TEMP%"), L"C:\\a\\%TEMP%");   // "qoqdir ." in such a folder
    // and a relative name ("qoqdir x\%TEMP%"), which goes through the current folder
    CHECK_EQ(resolveArgument(L"x\\%TEMP%"), joinPath(cwd, L"x\\%TEMP%"));

    // childToward: selects the folder you came from after going up
    CHECK_EQ(childToward(L"C:\\Users", L"C:\\Users\\me\\Documents"), L"me");
    CHECK_EQ(childToward(L"C:\\", L"C:\\Users"), L"Users");
    CHECK_EQ(childToward(L"c:\\users", L"C:\\Users\\me"), L"me");
    CHECK_EQ(childToward(L"", L"D:\\Photos"), L"D:\\");
    CHECK_EQ(childToward(L"C:\\Users", L"C:\\Users"), L"");
    CHECK_EQ(childToward(L"C:\\Use", L"C:\\Users\\me"), L"");
    CHECK_EQ(childToward(L"C:\\a", L"D:\\a\\b"), L"");
    CHECK_EQ(childToward(L"\\\\server\\share", L"\\\\server\\share\\x\\y"), L"x");
    // The same with "\\?\" in front of one: up from "\\?\C:\data." selects data. in C:\, then C:\ in This PC.
    CHECK_EQ(childToward(L"C:\\", L"\\\\?\\C:\\data."), L"data.");
    CHECK_EQ(childToward(L"\\\\server\\share", L"\\\\?\\UNC\\server\\share\\data."), L"data.");
    CHECK_EQ(childToward(L"", L"C:\\"), L"C:\\");
    CHECK_EQ(childToward(L"", L"\\\\?\\C:\\data."), L"C:\\");
    CHECK_EQ(childToward(L"", L"\\\\?\\C:"), L"C:\\");
    for (const std::wstring root : {L"\\\\?\\Volume{0}", L"\\\\?\\C:", L"\\\\?\\UNC\\srv\\share"})
        CHECK_EQ(childToward(root, root + L"\\x"), L"x");   // in front of both

    // isAbsolutePath: paths go to the folder loader, everything else is run as a command
    CHECK(isAbsolutePath(L"C:\\Windows"));
    CHECK(isAbsolutePath(L"D:\\"));
    CHECK(isAbsolutePath(L"\\\\server\\share"));
    CHECK(!isAbsolutePath(L"cmd"));
    CHECK(!isAbsolutePath(L"https://example.com"));
    CHECK(!isAbsolutePath(L"C:"));

    // isRelativePath: typed text that means a place in the current folder (after normalizePath), not a command
    CHECK(isRelativePath(L"."));
    CHECK(isRelativePath(L".\\sub"));
    CHECK(isRelativePath(L"..\\"));
    CHECK(isRelativePath(L"..\\other"));
    CHECK(isRelativePath(L"sub\\deeper"));
    CHECK(isRelativePath(L"a\\b.txt"));                    // a relative file: the loader opens it with Windows
    CHECK(isRelativePath(normalizePath(L"./sub")));
    CHECK(!isRelativePath(L"sub"));                      // a bare name: the list decides (hasFolder)
    CHECK(!isRelativePath(L"cmd"));
    CHECK(!isRelativePath(normalizePath(L"cmd /c dir")));
    CHECK(!isRelativePath(L"notepad a\\b.txt"));
    CHECK(!isRelativePath(normalizePath(L"https://example.com")) &&
          isAbsolutePath(normalizePath(L"\"C:\\Tools\\app.exe\" file.txt")));
    CHECK(!isRelativePath(L"shell:Downloads"));
    CHECK(!isRelativePath(L"C:\\Windows"));
    CHECK(!isRelativePath(L"\\\\server\\share"));
    CHECK(!isRelativePath(L""));
    // A server without a share is a (bad) network path, not a place here.
    CHECK(isAbsolutePath(L"\\\\server") && !isRelativePath(L"\\\\server") && isAbsolutePath(L"C:\\"));
    CHECK(!isAbsolutePath(L"C:a") && !isAbsolutePath(L"\\a") && !isAbsolutePath(L"cmd") && !isAbsolutePath(L""));

    // parseCommandLine: switches, plus plain folders
    {
        CommandLine c = parseCommandLine({L".", L"--tab=C:\\A", L"--tab=c:\\a", L"-t=C:\\My Files\\"});
        CHECK(c.error.empty() && !c.help && !c.selfTest);   // c:\a is C:\A again: kept once
        CHECK(c.folders.size() == 3);
        CHECK_EQ(c.folders.size() == 3 ? c.folders[0] : L"", normalizePath(cwd));
        CHECK_EQ(c.folders.size() == 3 ? c.folders[1] : L"", L"C:\\A");
        CHECK_EQ(c.folders.size() == 3 ? c.folders[2] : L"", L"C:\\My Files");
        CHECK(parseCommandLine({}).folders.empty());
        CHECK(parseCommandLine({L"-h"}).help && parseCommandLine({L"-?"}).help);
        CHECK(parseCommandLine({L"--selftest"}).selfTest);
        CHECK_EQ(parseCommandLine({L"-x"}).error, L"Unknown option: -x");
        // A network folder comes out as itself, and a name that starts with "-" is a folder too.
        CHECK_EQ(parseCommandLine({L"--tab=\\\\nas\\share\\"}).folders.at(0), L"\\\\nas\\share");
        // cmd turns `qoqdir "C:\"` into the argument C:" (trailing quote): cleaned to the drive root, not C:'s cwd.
        CHECK_EQ(parseCommandLine({L"C:\""}).folders.at(0), L"C:\\");
        CommandLine dash = parseCommandLine({L"--tab=-h"});
        CHECK(dash.error.empty() && !dash.help && dash.folders.size() == 1 && dash.folders[0].ends_with(L"\\-h"));
        // A trailing backslash is the same folder (one tab), and -t= takes a name starting with "-" as a folder too.
        CHECK(parseCommandLine({L"C:\\A", L"-t=C:\\A\\"}).folders.size() == 1);
        CommandLine td = parseCommandLine({L"-t=-h"});
        CHECK(td.error.empty() && td.folders.size() == 1 && td.folders[0].ends_with(L"\\-h"));
        CHECK(!parseCommandLine({L"--tab=C:\\A", L"-q"}).error.empty());
        CHECK(!parseCommandLine({L"-n"}).error.empty());               // -n no longer exists
        CHECK(!parseCommandLine({L"-tC:\\A"}).error.empty());          // nor -t without "="
    }

    // tabArgument: the folder a new window gets (5.8) comes back whole through Windows' command-line rules, a root's
    // closing backslash and a name that looks like an option or a variable included.
    for (const wchar_t* folder : {L"C:\\My Files", L"D:\\", L"\\\\nas\\share", L"C:\\-h", L"C:\\x\\%TEMP%",
                                  L"C:\\\u5831\u544A\\new folder"}) {
        std::vector<std::wstring> words = commandLineWords(L"qoqdir.exe " + tabArgument(folder));
        CHECK(words.size() == 2);
        CommandLine c = parseCommandLine(std::vector<std::wstring>(words.begin() + 1, words.end()));
        CHECK(c.error.empty() && c.folders.size() == 1);
        CHECK_EQ(c.folders.empty() ? L"" : c.folders[0], folder);
    }
    // The parser would mend "D:\" (a stray closing quote goes, and D: means D:\), but the quoting is right by itself.
    CHECK_EQ(tabArgument(L"D:\\"), L"--tab=\"D:\\\\\"");

    // PowerShell's own prompt, where an Enter starts a fresh line (5.10), and not a script's question or a line typed
    // after the prompt, which the Enter would answer or run.
    CHECK(isPowerShellPrompt(L"PS C:\\> ") && isPowerShellPrompt(L"PS C:\\Users\\me\\My Files> "));
    for (const wchar_t* text : {L"Opening the logs... ",
                                L"[Y] Yes  [A] Yes to All  [N] No  [L] No to All  [S] Suspend  [?] Help "
                                L"(default is \"Y\"): ",
                                L"type something: ", L">> ", L"PS C:\\> abc", L""})
        CHECK(!isPowerShellPrompt(text));

    // cascade: a title bar down and right, the same size; back at the work area's top left where it would leave it.
    {
        auto same = [](const RECT& a, const RECT& b) { return EqualRect(&a, &b) != 0; };
        RECT work{0, 0, 1920, 1040};
        CHECK(same(cascade({100, 100, 900, 700}, work, 30), {130, 130, 930, 730}));
        CHECK(same(cascade({100, 400, 900, 1010}, work, 30), {130, 430, 930, 1040}));   // just fits
        CHECK(same(cascade({100, 420, 900, 1020}, work, 30), {0, 0, 800, 600}));        // past the bottom
        CHECK(same(cascade({1500, 100, 1900, 700}, work, 30), {0, 0, 400, 600}));       // past the right edge
        CHECK(same(cascade({0, 0, 1920, 1040}, work, 30), {0, 0, 1920, 1040}));         // as big as the work area
        // A monitor left of the main one, with its taskbar at the top: its work area doesn't start at 0.
        RECT left{-1920, 40, 0, 1080};
        CHECK(same(cascade({-1800, 100, -1000, 700}, left, 30), {-1770, 130, -970, 730}));
        CHECK(same(cascade({-1800, 20, -1000, 620}, left, 10), {-1920, 40, -1120, 640}));   // above the work area
    }

    // samePath / extensionOf
    CHECK(samePath(L"C:\\Users", L"c:\\USERS"));
    CHECK(!samePath(L"C:\\Users", L"C:\\User"));
    CHECK_EQ(extensionOf(L"Photo.JPG"), L".jpg");
    CHECK_EQ(extensionOf(L"README"), L"");
    // As Windows finds one (PathFindExtensionW): none with a blank or a backslash after the period (5.3).
    CHECK_EQ(extensionOf(L"Mr. Smith"), L"");
    CHECK_EQ(extensionOf(L"v1.2\\notes"), L"");
    CHECK_EQ(extensionOf(L"v1.2 notes.txt"), L".txt");
    CHECK(isShortcut(L"C:\\Bookmarks\\Work.LNK") && isShortcut(L"site.url") && !isShortcut(L"notes.txt"));

    // sortItems: folders first, natural number order, ties by name
    {
        std::vector<Item> v = {file(L"file10.txt", 5), file(L"b", 0, true), file(L"file2.txt", 50),
                               file(L"a", 0, true), file(L"notes.md", 1)};
        sortItems(v, SortKey::Name, true);
        CHECK_EQ(names(v), L"a,b,file2.txt,file10.txt,notes.md");
        sortItems(v, SortKey::Name, false);
        CHECK_EQ(names(v), L"b,a,notes.md,file10.txt,file2.txt");
        sortItems(v, SortKey::Size, false);
        CHECK_EQ(names(v), L"b,a,file2.txt,file10.txt,notes.md");
        sortItems(v, SortKey::Size, true);   // 7.1: each column in both directions, folders first either way
        CHECK_EQ(names(v), L"a,b,notes.md,file10.txt,file2.txt");
        sortItems(v, SortKey::Type, true);
        CHECK_EQ(names(v), L"a,b,notes.md,file2.txt,file10.txt");
        sortItems(v, SortKey::Type, false);
        CHECK_EQ(names(v), L"b,a,file10.txt,file2.txt,notes.md");
    }

    // sortItems by date, both directions; equal dates fall back to the name
    {
        std::vector<Item> v = {dated(L"x.txt", 3), dated(L"y.txt", 1), dated(L"p.txt", 2), dated(L"q.txt", 2),
                               file(L"a", 0, true)};
        sortItems(v, SortKey::Modified, true);
        CHECK_EQ(names(v), L"a,y.txt,p.txt,q.txt,x.txt");
        sortItems(v, SortKey::Modified, false);
        CHECK_EQ(names(v), L"a,x.txt,q.txt,p.txt,y.txt");
    }

    // Names outside ASCII (Chinese, an emoji as a surrogate pair) and a path far beyond MAX_PATH
    CHECK_EQ(leafName(L"C:\\\u5831\u544A\\\U0001F600.JPG"), L"\U0001F600.JPG");
    CHECK_EQ(parentPath(L"C:\\\u5831\u544A\\\U0001F600.JPG"), L"C:\\\u5831\u544A");
    CHECK_EQ(joinPath(L"C:\\\u5831\u544A", L"\U0001F600.JPG"), L"C:\\\u5831\u544A\\\U0001F600.JPG");
    CHECK_EQ(extensionOf(L"\U0001F600.JPG"), L".jpg");
    CHECK_EQ(normalizePath(L"c:/\u5831\u544A/"), L"C:\\\u5831\u544A");
    {
        std::wstring deep = L"C:\\" + std::wstring(300, L'a') + L"\\b";   // 305 characters
        CHECK_EQ(normalizePath(deep + L"\\"), deep);
        CHECK_EQ(parentPath(deep), deep.substr(0, 303));
        CHECK_EQ(leafName(deep), L"b");
    }

    // sortItems by Type uses the type name shown in the list (when known), like Explorer
    {
        std::vector<Item> v = {file(L"b.txt"), file(L"a.zip"), file(L"c.docx"), file(L"a.txt"), file(L"c.txt")};
        auto type = [](const wchar_t* name) { return std::make_shared<const std::wstring>(name); };
        v[0].type = type(L"Text Document");
        v[1].type = type(L"Compressed (zipped) Folder");
        v[2].type = type(L"Microsoft Word Document");
        v[3].type = type(L"Text Document");   // the same type: by name
        v[4].type = type(L"text document");   // the same but for letter case: by name too
        sortItems(v, SortKey::Type, true);
        CHECK_EQ(names(v), L"a.zip,c.docx,a.txt,b.txt,c.txt");
        sortItems(v, SortKey::Type, false);
        CHECK_EQ(names(v), L"c.txt,b.txt,a.txt,c.docx,a.zip");
    }

    // A type the shell names as blank is known too: it sorts first, not by its extension among the others
    {
        std::vector<Item> v = {file(L"z.cfg"), file(L"y.bat"), file(L"x.zip")};
        auto type = [](const wchar_t* name) { return std::make_shared<const std::wstring>(name); };
        v[0].type = type(L"");
        v[1].type = type(L"Windows Batch File");
        v[2].type = type(L"Compressed (zipped) Folder");
        sortItems(v, SortKey::Type, true);
        CHECK_EQ(names(v), L"z.cfg,x.zip,y.bat");
    }

    // qoqdir.ini's [Window] section, read in one go: keys in lower case, the first of one there twice, no spaces, tabs,
    // carriage returns or quotes round them, and a line that is no key left out
    {
        const wchar_t text[] = L"X=10\0 Width = 300 \0x=99\0Quoted=\"5\"\0junk\0\tTab\r=\t7\r\0";
        std::map<std::wstring, std::wstring> v = parseIniSection(std::wstring_view(text, std::size(text) - 1));
        CHECK(v.size() == 4 && !v.count(L"junk"));
        CHECK_EQ(v[L"x"], L"10");
        CHECK_EQ(v[L"width"], L"300");
        CHECK_EQ(v[L"quoted"], L"5");
        CHECK_EQ(v[L"tab"], L"7");
    }

    // iniText: qoqdir.ini saved by hand as UTF-8 with its mark is read as UTF-8, the mark dropped, so the first
    // section keeps its name when the file is turned into UTF-16 for Home (5.11); a plain ASCII one stays as it is.
    CHECK_EQ(iniText("\xEF\xBB\xBF[Window]\r\nHome=C:\\caf\xC3\xA9\r\n"), L"[Window]\r\nHome=C:\\café\r\n");
    CHECK_EQ(iniText("[Window]\r\nX=1\r\n"), L"[Window]\r\nX=1\r\n");
    CHECK_EQ(iniText(""), L"");

    // sortItems orders names exactly as Windows' StrCmpLogicalW (Explorer) does, tricky names included
    {
        std::vector<std::wstring> want = {L"file10", L"file2", L"File1", L"file01", L"file 1", L"file_1", L"file-1",
            L"file1a", L"a", L"_a", L"(a)", L"!a", L"a b", L"New folder (10)", L"New folder", L"New folder (2)", L"v1.10",
            L"v1.2.9", L"報告10.pdf", L"報告2.pdf", L"１２", L"äbc", L"abc", L"straße",
            L"strasse", L"\U0001F600.jpg", L"12345678901234567891", L"12345678901234567890", L"IMG_0100.JPG", L"img_0099.jpg"};
        std::vector<Item> v;
        for (const std::wstring& n : want) v.push_back(file(n.c_str()));
        sortItems(v, SortKey::Name, true);
        std::stable_sort(want.begin(), want.end(),
                         [](const std::wstring& a, const std::wstring& b) { return StrCmpLogicalW(a.c_str(), b.c_str()) < 0; });
        std::wstring expected;
        for (const std::wstring& n : want) expected += (expected.empty() ? L"" : L",") + n;
        CHECK_EQ(names(v), expected);
    }

    // rowAfterDeleting: the item that takes the first deleted one's place, else the one before it
    CHECK(rowAfterDeleting({3, 4, 5}, 10) == 6);
    CHECK(rowAfterDeleting({9}, 10) == 8);
    CHECK(rowAfterDeleting({0, 9}, 10) == 1);   // not contiguous: row 1 moves into row 0's place
    CHECK(rowAfterDeleting({2, 7}, 10) == 3);
    CHECK(rowAfterDeleting({0, 1, 2, 3, 4, 5, 6, 7, 8, 9}, 10) == -1);
    CHECK(rowAfterDeleting({}, 5) == -1);

    // ItemFilter
    auto matchesFilter = [](const Item& it, const wchar_t* filter) { return ItemFilter(filter).matches(it); };
    CHECK(matchesFilter(file(L"Holiday Photo.jpg"), L"photo"));
    CHECK(matchesFilter(file(L"Holiday Photo.jpg"), L""));
    CHECK(!matchesFilter(file(L"Holiday Photo.jpg"), L"video"));
    CHECK(matchesFilter(file(L"report.PDF"), L"*.pdf"));
    CHECK(!matchesFilter(file(L"report.pdf.txt"), L"*.pdf"));
    // Letters beyond English, and their case: Windows' own matcher missed these under a Chinese code page.
    CHECK(matchesFilter(file(L"資料.txt"), L"資*"));
    CHECK(matchesFilter(file(L"ÄBC.txt"), L"äbc*"));
    CHECK(matchesFilter(file(L"a.png"), L"*.jpg; *.png") && !matchesFilter(file(L"a.gif"), L"*.jpg;*.png"));
    // Spaces round a pattern are no part of it.
    CHECK(matchesFilter(file(L"a.jpg"), L"*.jpg ; *.png") && matchesFilter(file(L"a.pdf"), L"*.pdf "));
    CHECK(matchesFilter(file(L"abc"), L"a?c") && !matchesFilter(file(L"ac"), L"a?c"));
    // '?' is one character, and one like an emoji is two UTF-16 units. Half of one, in a broken name, is one.
    CHECK(matchesFilter(file(L"\U0001F600.txt"), L"?.txt") && !matchesFilter(file(L"\U0001F600.txt"), L"??.txt"));
    CHECK(matchesFilter(file(L"a\U0001F600z"), L"a?z") && matchesFilter(file(L"\U0001F600\U0001F601"), L"??"));
    CHECK(matchesFilter(file(L"a\U0001F600z"), L"*?z") && !matchesFilter(file(L"\U0001F600"), L"*??"));
    CHECK(matchesFilter(file(L"a\xD83Dz"), L"a?z"));
    {
        // One filter, made once, for many items: what one item left behind doesn't count for the next.
        ItemFilter wild(L"*.PDF; b*");
        CHECK(wild.matches(file(L"long enough to need room.pdf")) && !wild.matches(file(L"a.txt")));
        CHECK(wild.matches(file(L"B")) && !wild.matches(file(L"a")));
        ItemFilter plain(L"OTO");
        CHECK(plain.matches(file(L"Holiday Photo.jpg")) && !plain.matches(file(L"video.mp4")));
    }
    {
        // Windows' matcher took 8.8 s here, 4 to 9 times longer with each star; the filter runs it on every file.
        ULONGLONG best = ~0ULL;
        for (int round = 0; round < 3; ++round) {   // the best of three: a busy PC can hold one of them up
            ULONGLONG start = GetTickCount64();
            CHECK(!matchesFilter(file(std::wstring(40, L'a').c_str()), L"*a*a*a*a*a*a*a*b"));
            best = std::min(best, GetTickCount64() - start);
        }
        CHECK(best < 100);
    }

    // listFolder
    {
        Listing l = listFolder(L"C:\\Windows", false);
        CHECK(l.error == 0);
        CHECK(!l.items.empty());
        bool dots = false;
        for (const auto& it : l.items) dots |= it.name == L"." || it.name == L"..";
        CHECK(!dots);
        CHECK(listFolder(L"C:\\definitely\\not\\here", false).error != 0);
        CHECK(!listFolder(L"", false).items.empty());   // at least one drive
        // A path that is a file is reported as such (the app then opens the file instead).
        Listing asFile = listFolder(exePath(), false);
        CHECK(asFile.error != 0 && asFile.isFile);
        CHECK(!listFolder(L"C:\\definitely\\not\\here", false).isFile);
        // A tab's own folder that turns out to be a file reads the folder it is in, and names the file.
        Listing tabOnFile = listTabFolder(exePath(), false);
        CHECK(tabOnFile.error == 0 && samePath(tabOnFile.path, parentPath(exePath())) &&
              samePath(tabOnFile.file, leafName(exePath())) && !tabOnFile.items.empty());
        Listing tabOnFolder = listTabFolder(L"C:\\Windows", false);
        CHECK(tabOnFolder.error == 0 && samePath(tabOnFolder.path, L"C:\\Windows") && tabOnFolder.file.empty());
        CHECK(listTabFolder(L"C:\\definitely\\not\\here", false).error != 0);
        // A read that a newer load replaced stops early, keeping nothing (System32 has hundreds of entries).
        wchar_t sys[MAX_PATH];
        GetSystemDirectoryW(sys, MAX_PATH);
        Listing stopped = listFolder(sys, false, [] { return true; });
        CHECK(stopped.error == ERROR_OPERATION_ABORTED && stopped.items.empty());
        CHECK(listFolder(sys, false, [] { return false; }).items.size() > 256);
    }

    // dropKeys: a plain drag that could move files goes on as a right-button drag, so Windows asks (5.8); a key held, a
    // drag that can only copy, a right-drag and the drop itself (no button down) go on as they are.
    {
        DWORD any = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;
        CHECK(dropKeys(MK_LBUTTON, any) == MK_RBUTTON);
        CHECK(dropKeys(MK_LBUTTON, DROPEFFECT_MOVE) == MK_RBUTTON);
        CHECK(dropKeys(MK_LBUTTON | MK_CONTROL, any) == (MK_LBUTTON | MK_CONTROL));
        CHECK(dropKeys(MK_LBUTTON | MK_SHIFT, any) == (MK_LBUTTON | MK_SHIFT));
        CHECK(dropKeys(MK_LBUTTON | MK_ALT, any) == (MK_LBUTTON | MK_ALT));
        CHECK(dropKeys(MK_LBUTTON, DROPEFFECT_COPY | DROPEFFECT_LINK) == MK_LBUTTON);
        CHECK(dropKeys(MK_RBUTTON, any) == MK_RBUTTON);
        CHECK(dropKeys(0, any) == 0);
    }

    // dropBack: a drop into the folder the files are in, into a folder they carry or into a folder inside that one
    // leaves them where they are (4.8); a folder whose name only starts the same is another folder.
    {
        std::vector<std::wstring> file{L"C:\\w\\a.txt"}, both{L"C:\\w\\a.txt", L"C:\\w\\sub"};
        CHECK(dropBack(L"C:\\w", file) == DropBack::source);
        CHECK(dropBack(L"c:\\W", file) == DropBack::source);
        CHECK(dropBack(L"C:\\w\\sub", both) == DropBack::itself);
        CHECK(dropBack(L"C:\\w\\SUB\\in", both) == DropBack::itself);
        CHECK(!dropBack(L"C:\\w\\sub2", both));
        CHECK(!dropBack(L"C:\\other", both));
        CHECK(!dropBack(L"C:\\w", {}));
        CHECK(dropBack(L"C:\\", {L"C:\\a.txt"}) == DropBack::source);
        CHECK(dropBack(L"\\\\srv\\share", {L"\\\\srv\\share\\a.txt"}) == DropBack::source);
        CHECK(dropBack(L"\\\\srv\\share\\d\\e", {L"\\\\srv\\share\\d"}) == DropBack::itself);
    }

    // The notes' variables (5.12): set in a block, filled in where a line starts with "use".
    {
        const std::wstring home = L"C:\\Users\\me";
        const std::wstring notes = L"some text\r\n  set on  \r\npath proj = D:\\my work\r\npath usb = e:\\\r\n\r\n"
                                   L"number tries = 3\r\n\tname host=server01\r\nname d = E\r\npath me = C:\\Users\\me\\\r\n"
                                   L"set off\r\npath later = D:\\x\r\n";
        auto fill = [&](const wchar_t* line) { return fillIn(line, notes, home); };
        // A command: the first word is the program, and a value stays in the word its mark is in.
        Filled f = fill(L" use robocopy {proj} E:\\backup /MIR /R:{tries} ");
        CHECK_EQ(f.text, L"robocopy \"D:\\my work\" E:\\backup /MIR /R:3");
        CHECK(f.error.empty() && f.used && !f.path && f.plain == 0 && f.whole.empty());
        CHECK_EQ(fill(L"use tool --out={proj}\\a {host}:{tries}").text, L"tool \"--out=D:\\my work\\a\" server01:3");
        // Quotes typed round a word stay one pair round it, and a backslash before the closing one is doubled: it would
        // make the quote a part of the word.
        CHECK_EQ(fill(L"use tool \"{proj}\\a b\" \"{usb}\" {usb} \"\"").text, L"tool \"D:\\my work\\a b\" \"E:\\\\\" E:\\ \"\"");
        CHECK_EQ(fill(L"use tool \"C:\\dir\\\" {tries}").text, L"tool \"C:\\dir\\\\\" 3");
        CHECK_EQ(fill(L"use tool {usb}\\x {usb}\\\\x").text, L"tool E:\\x E:\\\\x");   // E:\ and \x: one backslash
        CHECK_EQ(fillIn(L"use tool {my_dir}", L"set on\r\npath my_dir = D:\\x\r\nset off", home).text, L"tool D:\\x");
        // The block in a later note: the page break before it ends a line (5.12).
        CHECK_EQ(fillIn(L"use tool {a}", L"milk\fset on\r\npath a = D:\\x\r\nset off", home).text, L"tool D:\\x");
        // Windows' own rules give each word back whole.
        f = fill(L"use tool \"{proj}\\a b\" {usb} \"{usb}\" {proj}\\ /x:{tries}");
        std::vector<std::wstring> whole{L"tool", L"D:\\my work\\a b", L"E:\\", L"E:\\", L"D:\\my work\\", L"/x:3"};
        CHECK(commandLineWords(f.text) == whole);
        // Quotes anywhere else are refused, and a quote after a backslash, which does not end a word.
        const wchar_t* quotes = L"In a \"use\" line, quotes go round a whole word";
        CHECK_EQ(fill(L"use tool /D:\"{proj}\"").error, quotes);
        CHECK_EQ(fill(L"use tool \"a\\\"b\" {tries}").error, quotes);
        CHECK_EQ(fill(L"use tool \"a\\\" {tries}\"").error, quotes);
        CHECK_EQ(fill(L"use tool {tries} \"open").error, quotes);
        CHECK_EQ(fill(L"use tool \"a\"\"b\" {tries}").error, quotes);
        CHECK_EQ(fill(L"use tool /D:\"{proj}\"").text, L"use tool /D:\"{proj}\"");   // and the line stays as typed
        // A variable in the first word: a path, with the values in as they are, and never a command.
        f = fill(L"use {proj}\\sub dir\\a {tries}.txt");
        CHECK_EQ(f.text, L"D:\\my work\\sub dir\\a 3.txt");
        CHECK(f.used && f.path && f.error.empty() && f.whole.empty());
        CHECK_EQ(fill(L"use \\\\{host}\\share").text, L"\\\\server01\\share");
        CHECK(fill(L"use \"{proj}\\a.exe\" {usb}").path && fill(L"use {usb}").whole.empty());
        // A first word in quotes is all they hold, a blank in it and all.
        f = fill(L"use \"my {tries}\" {usb}");
        CHECK(f.path && f.error.empty() && f.whole.empty());
        // Every {name} in a "use" line has to be set, and the names are told apart by letter case.
        CHECK_EQ(fill(L"use tool {tries} {porj}").error, L"{porj} is not set");
        CHECK_EQ(fill(L"use tool {Proj}").error, L"{Proj} is not set");
        CHECK_EQ(fill(L"use tool {later}").error, L"{later} is not set");   // set after the block: not set
        CHECK_EQ(fillIn(L"use tool {a}", L"", home).error, L"{a} is not set");
        // Braces that hold no name are text, and so is a line with no variable in it, "use" and all.
        CHECK_EQ(fill(L"use tool {} {a b} {a-b} { {tries}").text, L"tool {} {a b} {a-b} { 3");
        CHECK_EQ(fill(L"use cases").text, L"use cases");
        CHECK(!fill(L"use cases").used && !fill(L"used {tries}").used);
        // Without "use" a line is as typed, unless it holds a variable that is set: the word was forgotten.
        f = fill(L"git log @{upstream}");
        CHECK(f.text == L"git log @{upstream}" && f.error.empty() && !f.used);
        CHECK_EQ(fill(L"robocopy {proj} E:\\x").error, L"Put \"use\" in front to fill in {proj}");
        CHECK_EQ(fill(L"Use tool {tries}").error, L"Put \"use\" in front to fill in {tries}");
        // How plain the values are that went in: the least of them counts.
        CHECK(fill(L"use tool {tries} {host}").plain == 2 && fill(L"use tool {usb} {tries}").plain == 1 &&
              fill(L"use tool {usb} {proj}").plain == 0);
        // A word that names a whole drive, share or home folder, whatever stands round the value.
        CHECK_EQ(fill(L"use del {usb}\\*").whole, L"E:\\");
        CHECK_EQ(fill(L"use robocopy {proj} {usb} /MIR").whole, L"E:\\");
        CHECK_EQ(fill(L"use tool --out={usb}\\*.txt").whole, L"E:\\");
        CHECK_EQ(fill(L"use tool \"{proj}\\..\\..\"").whole, L"D:\\");
        CHECK_EQ(fill(L"use tool {usb}\\...").whole, L"E:\\");   // read as Windows reads it: periods at the end are no name
        CHECK_EQ(fill(L"use format {d}:").whole, L"E:\\");
        CHECK_EQ(fill(L"use tool {me}\\*").whole, L"C:\\Users\\me");
        CHECK_EQ(fill(L"use tool \\\\{host}\\share").whole, L"\\\\server01\\share");
        // ...also where a value is a drive's letter or a server's name after something else in the word, and written
        // with forward slashes.
        CHECK_EQ(fill(L"use tool --out={d}:\\").whole, L"E:\\");
        CHECK_EQ(fill(L"use 7z x a.zip -o{d}:\\").whole, L"E:\\");
        CHECK_EQ(fill(L"use tool --out={d}:").whole, L"E:\\");
        CHECK_EQ(fill(L"use del {d}:/*").whole, L"E:\\");
        CHECK_EQ(fill(L"use tool --to=\\\\{host}\\share").whole, L"\\\\server01\\share");
        CHECK_EQ(fill(L"use robocopy //{host}/share D:\\x /MIR").whole, L"\\\\server01\\share");
        CHECK(fill(L"use scp a.txt {host}:").whole.empty() && fill(L"use tool {usb}\\\\x").whole.empty() &&
              fill(L"use tool /R:{tries}").whole.empty());
        // A web address's "//" starts no share, a drive's letter is no digit, and "E:." and "E:*.*" are of E:'s root.
        CHECK(fill(L"use tool \\\\{host}").whole.empty());   // a server alone is no share
        CHECK(fill(L"use curl http://{host}/status").whole.empty() && fill(L"use tool \\\\{host}\\*").whole.empty() &&
              fill(L"use tool --keep={tries}:").whole.empty() && fill(L"use del {tries}:\\*").whole.empty());
        CHECK_EQ(fill(L"use tool file:///{me}").whole, L"C:\\Users\\me");
        CHECK_EQ(fill(L"use robocopy D:\\empty {d}:. /MIR").whole, L"E:\\");
        CHECK_EQ(fill(L"use cmd /c del /q {d}:*.*").whole, L"E:\\");
        CHECK(fill(L"use robocopy {proj} {usb}\\backup /MIR").whole.empty() && fill(L"use tool {me}\\Documents").whole.empty() &&
              fill(L"use tool {tries} E:\\").whole.empty());   // E:\ typed in the line itself is there to be seen
        // And as an older program gets the word: under the western code page a full-width E is E there.
        {
            const std::wstring wide = L"set on\r\nname d = \uFF25\r\nname e = \uFF45\r\nname u = \uFF4D\uFF45\r\n"
                                      L"path p = \uFF25:\\\r\nset off";
            auto older = [&](const wchar_t* line) { return fillIn(line, wide, home, 1252).whole; };
            CHECK_EQ(older(L"use tool {d}:\\"), L"E:\\");
            CHECK_EQ(older(L"use format {e}:"), L"E:\\");
            CHECK_EQ(older(L"use tool -o{e}:\\"), L"E:\\");
            CHECK_EQ(older(L"use tool {p}"), L"E:\\");
            CHECK_EQ(older(L"use tool C:\\Users\\{u}"), L"C:\\Users\\me");
        }
        // The block: one wrong line, and no variable is set. Lines that can mean one say what is wrong.
        auto block = [&](const wchar_t* lines) {
            return fillIn(L"use tool {a}", L"set on\r\n" + std::wstring(lines) + L"\r\nset off", home);
        };
        CHECK_EQ(block(L"number a = 3").text, L"tool 3");
        CHECK_EQ(block(L"number a = 3\r\nnubmer b = 4").error, L"Not a setting: nubmer b = 4");
        CHECK_EQ(block(L"number a b = 3").error, L"Not a setting: number a b = 3");
        CHECK_EQ(block(L"number a").error, L"Not a setting: number a");
        CHECK_EQ(block(L"number=3").error, L"Not a setting: number=3");
        CHECK_EQ(block(L"number a-b = 3").error, L"Not a setting: number a-b = 3");
        CHECK_EQ(block(L"number a = 3\r\nname a = x").error, L"Set twice: a");
        CHECK_EQ(block(L"number a = 3\r\nset on").error, L"The notes have a second \"set on\"");
        CHECK_EQ(fillIn(L"use tool {a}", L"set on\r\nnumber a = 3", home).error, L"\"set on\" has no \"set off\"");
        // That before what the notes' lines after it would be as settings.
        CHECK_EQ(fillIn(L"use tool {a}", L"set on\r\nnumber a = 3\r\nsome text", home).error,
                 L"\"set on\" has no \"set off\"");
        CHECK_EQ(fillIn(L"use tool {a}", L"set on\r\nset off\r\nset on\r\nnumber a = 3\r\nset off", home).error,
                 L"The notes have a second \"set on\"");
        CHECK_EQ(fillIn(L"use tool {a}", L"Set on\r\nnumber a = 3\r\nset off", home).error, L"{a} is not set");   // not "set on"
        CHECK_EQ(fillIn(L"git log @{upstream}", L"set on\r\nnumber a = 3x\r\nset off", home).error, L"Not a number: 3x");
        CHECK(fillIn(L"git log upstream", L"set on\r\nnumber a = 3x\r\nset off", home).error.empty());
        // What each kind of variable may hold.
        for (const wchar_t* ok : {L"number a = 0", L"number a = 1.25", L"name a = server01", L"name a = _a-b.c",
                                  L"name a = \u5831\u544A", L"path a = D:\\", L"path a = d:\\my work\\",
                                  L"path a = \\\\nas\\share\\x",
                                  L"path a = D:\\a (b) & c's, [d] {e} =f; %g%!"})
            CHECK(block(ok).error.empty());
        for (const wchar_t* bad : {L"number a =", L"number a = .5", L"number a = 5.", L"number a = 1.2.3", L"number a = -1",
                                   L"number a = 1e3", L"name a = a b", L"name a = -x", L"name a = ..", L"name a = a/b",
                                   L"name a = a\"b", L"path a = work\\x", L"path a = D:", L"path a = D:\\a\\..\\b",
                                   L"path a = D:\\a\\.", L"path a = D:/a", L"path a = D:\\a\"b", L"path a = \"D:\\a\"",
                                   L"path a = D:\\a*", L"path a = D:\\a:b", L"path a = D:\\a\\\\", L"path a = D:\\a.",
                                   L"path a = \\\\?\\D:\\a", L"path a = D:\\a\tb", L"path a = \\\\.\\PhysicalDrive0",
                                   L"path a = \\\\.\\pipe\\x", L"path a = \\\\x", L"path a = \\\\\\"})
            CHECK(!block(bad).error.empty());
        CHECK_EQ(block(L"path a = d:\\my work\\").text, L"tool \"D:\\my work\"");   // kept as Windows writes it
        CHECK_EQ(block(L"number a = 3x").error, L"Not a number: 3x");
        CHECK_EQ(block(L"name a = a b").error, L"Not a name: a b");
        CHECK_EQ(block(L"path a = work").error, L"Not a path: work");
        // Ctrl+Enter on a line of the block says how the block stands. Other lines are none of its business.
        auto stands = [&](const std::wstring& text, const wchar_t* line) {
            bool wrong = false;
            std::optional<std::wstring> says = setsLine(text, line, wrong);
            return says ? (wrong ? L"wrong: " : L"") + *says : L"(not the block's)";
        };
        CHECK_EQ(stands(notes, L"set on"), L"6 variables set");
        CHECK_EQ(stands(notes, L"  path usb = e:\\ "), L"6 variables set");
        CHECK_EQ(stands(notes, L"set off"), L"6 variables set");
        CHECK_EQ(stands(notes, L"path later = D:\\x"), L"(not the block's)");
        CHECK_EQ(stands(notes, L"some text"), L"(not the block's)");
        CHECK_EQ(stands(L"set on\rnumber a = 3\rset off", L"number a = 3"), L"1 variable set");   // lines as the box ends them
        CHECK_EQ(stands(L"set on\r\nnumber a = 3x\r\nname b = x\r\nset off", L"name b = x"), L"wrong: Not a number: 3x");
        CHECK_EQ(stands(L"set on\r\nnumber a = 3", L"set on"), L"wrong: \"set on\" has no \"set off\"");
        CHECK_EQ(stands(L"just text\r\nset off", L"set off"), L"0 variables set");
        CHECK_EQ(stands(L"set on\r\nnumber a = 3\r\nset off\r\nset on\r\nnumber b = 4\r\nset off", L"number b = 4"),
                 L"wrong: The notes have a second \"set on\"");   // a later block's line is the blocks' too

        // Which programs read their arguments as commands, and how much of a value they take.
        CHECK(shellOf(L"C:\\Windows\\System32\\cmd.exe") == 1 && shellOf(L"CMD") == 1 && shellOf(L"pwsh.EXE") == 1 &&
              shellOf(L"powershell") == 1 && shellOf(L"C:\\x\\wt.exe") == 1 && shellOf(L"D:\\tools\\backup.BAT") == 1 &&
              shellOf(L"run.cmd") == 1 && shellOf(L"a.ps1") == 1);
        CHECK(shellOf(L"C:\\Windows\\System32\\bash.exe") == 2 && shellOf(L"sh") == 2 && shellOf(L"wsl.exe") == 2);
        CHECK(shellOf(L"robocopy.exe") == 0 && shellOf(L"C:\\cmd\\notepad.exe") == 0 && shellOf(L"cmdx") == 0 &&
              shellOf(L"my cmd.exe") == 0 && shellOf(L"notes.txt") == 0 && shellOf(L"") == 0);

        // Characters an older program would get as another: under the western code page a full-width quote, a double
        // prime and a full-width backslash, in Japan the yen sign. A letter with no place there arrives as "?".
        CHECK(!fitsCodePage(0xFF02, 1252) && !fitsCodePage(0x02BA, 1252) && !fitsCodePage(0xFF3C, 1252) &&
              !fitsCodePage(0x00A5, 932));
        CHECK(fitsCodePage(L'"', 1252) && fitsCodePage(0x00E9, 1252) && fitsCodePage(0x5831, 1252) &&
              fitsCodePage(0x201C, 1252) && fitsCodePage(0x00E9, 950) && fitsCodePage(0x5831, 950) &&
              fitsCodePage(0xFF02, 950) && fitsCodePage(0xFF02, CP_UTF8));

        // Characters that would not show in the question about a line.
        for (int unseen : {0x202E, 0x2066, 0x200B, 0x001B, 0xFEFF, 0x061C, 0x180E, 0x115F, 0x1160, 0x3164, 0xFFA0,
                           0xFE00, 0xFE0F, 0x034F})
            CHECK(hasUnseen(std::wstring(L"a") + wchar_t(unseen) + L"b"));
        CHECK(hasUnseen(L"a\U000E0041b") && hasUnseen(L"a\U000E0100b"));   // a tag letter, a variation selector
        CHECK(!hasUnseen(L"") && !hasUnseen(L"notepad\t\"C:\\a b\\\u5831\u544A (1).txt\" \u00e9 \U0001F600"));
    }

    // The rows the run question shows a long line in (5.12): never between an emoji's two halves.
    CHECK_EQ(inRows(L"abcdef", 3), L"abc\ndef");
    CHECK_EQ(inRows(L"ab\U0001F600c", 3), L"ab\n\U0001F600c");
    CHECK_EQ(inRows(L"", 3), L"");
    // Several notes in one file, a page break between each and the next (5.12): no page break is one note, and one
    // at the end is an empty note after the rest. Joined, they come back as they were; a page break inside a note
    // becomes a blank, as it would start another note.
    CHECK(splitNotes(L"") == std::vector<std::wstring>{L""});
    CHECK(splitNotes(L"milk\r\ntea") == std::vector<std::wstring>{L"milk\r\ntea"});
    CHECK((splitNotes(L"a\fb c\f") == std::vector<std::wstring>{L"a", L"b c", L""}));
    CHECK_EQ(joinNotes({L"a", L"b c", L""}), L"a\fb c\f");
    CHECK_EQ(joinNotes({L"x\fy", L"z"}), L"x y\fz");
    CHECK(splitNotes(joinNotes({L"one\r\n", L"", L"three"})) == (std::vector<std::wstring>{L"one\r\n", L"", L"three"}));
    // A note's name is its first line with text, blanks round it dropped; one with none has no name.
    CHECK_EQ(noteName(L"\r\n \t\r\n  milk & tea \r\nlater"), L"milk & tea");
    CHECK_EQ(noteName(L"tea"), L"tea");
    CHECK_EQ(noteName(L" \r\n\t"), L"");
    // A note's lines sorted as Excel sorts a column (5.12): numbers first by value, then text, case aside and letter by
    // letter (item10 before item2), blank lines last; Z to A the text first, then the numbers, blank lines still last.
    // Lines that sort alike keep their order. Selected, only the lines the selection touches, whole.
    auto lineSort = [](std::wstring_view text, size_t from, size_t to, bool descending, const wchar_t* language = L"en-US") {
        SortedLines s = sortLines(text, from, to, descending, language);
        return std::to_wstring(s.from) + L"-" + std::to_wstring(s.to) + L" " + s.text;
    };
    CHECK_EQ(lineSort(L"b\r10\ra\r\r9\rB", 0, 0, false), L"0-11 9\r10\ra\rb\rB\r");
    CHECK_EQ(lineSort(L"b\r10\ra\r\r9\rB", 0, 0, true), L"0-11 b\rB\ra\r10\r9\r");
    CHECK_EQ(lineSort(L"item2\ritem10", 0, 0, false), L"0-12 item10\ritem2");
    CHECK_EQ(lineSort(L"-3\r2.5\ra\r.5\r+1\r1.2.3\r 7 \r \t\r1e3", 0, 0, false), L"0-31 -3\r.5\r+1\r2.5\r 7 \r1e3\r1.2.3\ra\r \t");
    CHECK_EQ(lineSort(L"b\ra\r", 0, 0, false), L"0-4 a\rb\r");
    CHECK_EQ(lineSort(L"c\rb\ra\rz", 3, 5, false), L"2-5 a\rb");   // from b's line end into a's line
    CHECK_EQ(lineSort(L"c\rb\ra\rz", 2, 6, false), L"2-5 a\rb");   // up to z's start: z stays
    CHECK_EQ(lineSort(L"b\ra", 0, 99, false), L"0-3 a\rb");
    CHECK_EQ(lineSort(L"", 0, 0, true), L"0-0 ");
    // Excel's other numbers, as it reads them typed: commas between groups of three, %, an exponent, brackets for a
    // negative one, money, full width; and what it takes for text: other commas, a sign with brackets, $ with %.
    CHECK_EQ(lineSort(L"1,234\r50%\r1e3\r(5)\r$5\r１２\r12,34\rx\rNT$7\r€6\r$5%", 0, 0, false),
             L"0-43 (5)\r50%\r$5\r€6\rNT$7\r１２\r1e3\r1,234\r$5%\r12,34\rx");
    CHECK_EQ(lineSort(L"x\r1,2345678\r(-5)\r1e\r5$\r$-5\r(5 %)\r%50", 0, 0, false),
             L"0-36 $-5\r(5 %)\r%50\r(-5)\r1,2345678\r1e\r5$\rx");
    // Text in Excel's language: Chinese by strokes in Chinese (Taiwan), in Unicode's order in English.
    CHECK_EQ(lineSort(L"中文\r一\r二\r三\r日本\r阿\r張", 0, 0, false, L"zh-TW"), L"0-15 一\r二\r三\r中文\r日本\r阿\r張");
    CHECK_EQ(lineSort(L"中文\r一\r二\r三\r日本\r阿\r張", 0, 0, false), L"0-15 一\r三\r中文\r二\r張\r日本\r阿");

    // A library error that would throw stops the program with exit code 3, and the crash log names it, as an
    // exception nothing caught (4.10).
    {
        wchar_t temp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, temp);
        std::wstring dir = joinPath(temp, L"qoqdir-unit-tests");
        CreateDirectoryW(dir.c_str(), nullptr);
        std::wstring log = joinPath(dir, L"qoqdir-crash.log");
        DeleteFileW(log.c_str());
        CHECK(runSelf(L"--throw", dir) == 3);
        std::string line = readFile(log);
        CHECK(line.find("out_of_range") != std::string::npos && line.find("map::at") != std::string::npos);
        // The same on a thread that nothing of the startup code wraps.
        DeleteFileW(log.c_str());
        CHECK(runSelf(L"--throw-in-thread", dir) == 3);
        line = readFile(log);
        CHECK(line.find("out_of_range") != std::string::npos && line.find("map::at") != std::string::npos);
        // The build's own checks are in the code that runs, whatever the optimizer did across files: an int that
        // overflows traps (an illegal instruction), and a bad index fails _GLIBCXX_ASSERTIONS' check.
        DeleteFileW(log.c_str());
        CHECK(DWORD(runSelf(L"--overflow", dir)) == 0xC000001D);
        CHECK(readFile(log).find("Exception 0xC000001D") != std::string::npos);
        DeleteFileW(log.c_str());
        CHECK(runSelf(L"--bad-index", dir) == 3);
        line = readFile(log);
        CHECK(line.find("Assertion") != std::string::npos && line.find('\n') == line.size() - 1);   // one line, as all
        // The program this one was started from is named (main.cpp sends PowerShell, and only PowerShell, an Enter).
        CHECK(runSelf(L"--parent", dir) == 0);
        DeleteFileW(log.c_str());
        RemoveDirectoryW(dir.c_str());
    }

    // Random inputs from a fixed seed, against Windows' own functions: what the core makes of names, filters, paths,
    // command lines and letter case is what Windows makes of them. Each check shows the first input that differs.
    {
        std::mt19937 rng(20261203);
        auto any = [&](const std::vector<std::wstring>& parts, unsigned most) {   // 1 to `most` of them, end to end
            std::wstring s;
            for (unsigned n = 1 + rng() % most; n > 0; --n) s += parts[rng() % parts.size()];
            return s;
        };
        // Sorting: each name comes after the one before it in StrCmpLogicalW's (Explorer's) order.
        std::wstring sorted;
        for (int round = 0; round < 300 && sorted.empty(); ++round) {
            std::vector<Item> v;
            for (int i = 0; i < 12; ++i)
                v.push_back(file(any({L"0", L"1", L"2", L"9", L"10", L"007", L"a", L"B", L"z", L" ", L".", L"-", L"_",
                                      L"(", L"ä", L"ß", L"é", L"報", L"１", L"٣", L"\U0001F600", L"Ω"}, 4).c_str()));
            sortItems(v, SortKey::Name, true);
            for (size_t i = 1; i < v.size() && sorted.empty(); ++i)
                if (StrCmpLogicalW(v[i - 1].name.c_str(), v[i].name.c_str()) > 0) sorted = v[i - 1].name + L" | " + v[i].name;
        }
        CHECK_EQ(sorted, L"");
        // Wildcard filters, as PathMatchSpecW matches them, with patterns it reads the same way: no "." (it makes "*.*"
        // match every name), no run of stars (there "a**" takes no "a", where a run is one star), no "?" at the end
        // (there it may take no character, as in DOS, where "?" is one), and short ones (it tries every way of
        // splitting a name between the stars).
        std::wstring filtered;
        for (int round = 0; round < 3000 && filtered.empty(); ++round) {
            std::wstring name = any({L"a", L"b", L"A", L"B", L"1", L"-"}, 8), pattern = any({L"a", L"B", L"1", L"*", L"?"}, 5);
            if (pattern.find_first_of(L"*?") != std::wstring::npos && pattern.find(L"**") == std::wstring::npos &&
                pattern.back() != L'?' &&
                ItemFilter(pattern).matches(file(name.c_str())) != bool(PathMatchSpecW(name.c_str(), pattern.c_str())))
                filtered = name + L" ~ " + pattern;
        }
        CHECK_EQ(filtered, L"");
        // Paths: "." and ".." resolved as GetFullPathNameW resolves them, also where normalizePath does it itself: a
        // name that ends in a period ("d.") keeps a path in its "\\?\" form, which Windows takes as it is. A twin with
        // "dX" in that name's place goes through GetFullPathNameW instead. Normalizing again changes nothing.
        std::wstring resolved;
        for (int round = 0; round < 2000 && resolved.empty(); ++round) {
            bool share = rng() % 2;
            std::wstring tail = any({L"\\a", L"\\b c", L"\\報告", L"\\.", L"\\..", L"\\d."}, 6), twin = tail;
            for (size_t at; (at = twin.find(L"\\d.")) != std::wstring::npos;) twin[at + 2] = L'X';
            std::wstring want = normalizePath((share ? L"\\\\srv\\sh" : L"C:") + twin);
            for (size_t at; (at = want.find(L"\\dX")) != std::wstring::npos;) want[at + 2] = L'.';
            want = asNamed(want);
            std::wstring got = normalizePath((share ? L"\\\\?\\UNC\\srv\\sh" : L"\\\\?\\C:") + tail);
            if (got != want || normalizePath(got) != got) resolved = tail + L" -> " + got + L" / " + want;
        }
        CHECK_EQ(resolved, L"");
        // Command lines: a folder for --tab= (Open in new window, 5.8) and the values a "use" line puts in its words come
        // back whole from CommandLineToArgvW (commandLineWords), blanks and the backslashes they end in included.
        std::wstring split;
        for (int round = 0; round < 1000 && split.empty(); ++round) {
            std::wstring folder = L"C:\\" + any({L"a", L" ", L"\\", L"報", L"\t"}, 8);
            if (commandLineWords(L"qoqdir.exe " + tabArgument(folder)) != std::vector<std::wstring>{L"qoqdir.exe", L"--tab=" + folder})
                split = folder;
            std::wstring path = rng() % 4 ? L"C:" + any({L"\\a", L"\\b c", L"\\報", L"\\x1"}, 4) : L"C:\\";
            std::wstring name = L"n" + any({L"a", L"1", L"_", L"-", L"."}, 5);
            Filled f = fillIn(L"use prog.exe {p} \"x {p} y\" a{n}b --o={p}",
                              L"set on\r\npath p = " + path + L"\r\nname n = " + name + L"\r\nset off", L"C:\\Users\\me", CP_UTF8);
            std::vector<std::wstring> want = {L"prog.exe", path, L"x " + path + L" y", L"a" + name + L"b", L"--o=" + path};
            if (split.empty() && (!f.error.empty() || commandLineWords(f.text) != want)) split = f.error.empty() ? f.text : f.error;
        }
        CHECK_EQ(split, L"");
        // Letter case: lower case makes two spellings one exactly when Windows' own comparison does (samePath, as the
        // file system compares names), since some lists here are keyed by lower case. Not so past U+FFFF (Deseret's
        // U+10400 and U+10428 are one letter in lower case, two to Windows), where lower case keys only a fallback
        // that an exact match goes before (FileList::select), the tree's shortcut icons and the save lock.
        std::wstring cased;
        for (int round = 0; round < 3000 && cased.empty(); ++round) {
            std::vector<std::wstring> letters = {L"a", L"A", L"i", L"I", L"ı", L"İ", L"σ", L"ς", L"Σ", L"ß", L"ẞ", L"k",
                                                 L"K", L"\u212A", L"ǅ", L"ǆ", L"Ǆ", L"\u03A9", L"\u2126", L"\u00B5", L"\u039C"};
            std::wstring a = any(letters, 2), b = any(letters, 2);
            if (samePath(a, b) != (toLower(a) == toLower(b))) cased = a + L" / " + b;
        }
        CHECK_EQ(cased, L"");
    }

    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("all tests passed\n");
    return 0;
}
