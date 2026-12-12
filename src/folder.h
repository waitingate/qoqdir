#pragma once
// Folder contents and path rules, with no UI, so all of it is unit-tested. Paths are plain Win32 paths
// ("C:\Users", "\\server\share\dir"); "" is This PC, the list of drives.

#include "util.h"

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <type_traits>

#include <shellapi.h>

// ---------------------------------------------------------------- paths

std::wstring joinPath(const std::wstring& dir, const std::wstring& name);
std::wstring parentPath(const std::wstring& path);   // "" when the parent is This PC
std::wstring leafName(const std::wstring& path);
std::wstring displayName(const std::wstring& path);  // leaf name, or "This PC"
std::wstring locationText(const std::wstring& path); // for the address bar: the path, or "This PC"
// Name of the child of 'ancestor' that leads to 'descendant', or "" if it is not inside.
std::wstring childToward(std::wstring ancestor, std::wstring descendant);
bool samePath(const std::wstring& a, const std::wstring& b);
bool isDirectory(const std::wstring& path);
bool exists(const std::wstring& path);           // a file or a folder is there
bool isAbsolutePath(const std::wstring& path);   // "C:\..." or "\\server\...", not a command like "cmd"
bool isRelativePath(const std::wstring& text);   // ".", "..\x", "sub\deeper": a place here, not a command
// Cleans up a path; "" for This PC. Leaves %VARS% alone: a folder may really be named "%TEMP%".
std::wstring normalizePath(std::wstring text);
// Whether a name in the path ends in a period or a blank ("data.", as WSL can make one). Windows drops that end from a
// plain path, which then names another item ("data") or none, and the shell takes such a name for that other item too.
bool losesNameEnd(const std::wstring& path);
// The path with "\\?\" in front when a name in it ends so, as a folder is read by: there Windows takes each name as it
// is, and "." and ".." go by name (normalizePath, joinPath). Otherwise as it is.
std::wstring asNamed(const std::wstring& path);
// The names in the path that some Windows take for a device ("CON", "com1", "COM0", "nul.txt"), in order. Its shell
// has no item for a file or folder of such a name, which WSL or a checkout made on Linux can give one; which of them
// this Windows takes so is its shell's to say (takenForDevice).
std::vector<std::wstring> deviceLikeNames(const std::wstring& path);

// ---------------------------------------------------------------- typed text and the command line

std::wstring expandVars(const std::wstring& text);     // only for what the user typed (5.3), and a bookmark's fields
std::wstring resolveArgument(const std::wstring& arg); // a command-line folder, relative to the current one
std::wstring parentProcessName();   // the program this one was started from ("powershell.exe"), lower case; "" if unknown
// Whether the text before the cursor on a console's row is PowerShell's own prompt ("PS C:\Users\me> "), where an Enter
// typed into its input starts a fresh line: not a script's question, nor text typed after the prompt.
bool isPowerShellPrompt(std::wstring_view text);

// The command line: qoqdir [switches] [folders...] (see 5.10 in docs/SPEC.md).
struct CommandLine {
    std::vector<std::wstring> folders;   // -t= / --tab= folders and plain folders, in order, each once
    bool help = false;                   // -h, --help or -?
    bool selfTest = false;               // --selftest
    std::wstring error;                  // a mistake to show with the help
};
CommandLine parseCommandLine(const std::vector<std::wstring>& args);
// "--tab=" and the folder, for a Qoqdir started on it (Open in new window, 5.8), quoted so that the command-line rules
// give it back whole.
std::wstring tabArgument(const std::wstring& folder);
std::vector<std::wstring> commandLineWords(const std::wstring& line);   // as Windows splits it (CommandLineToArgvW)

// ---------------------------------------------------------------- a command's codes

// A command typed in the address bar or run from the notes has codes for the list's selection filled in (5.12): %f each
// selected item's path, %F all of them, %n each one's name, %N all names, %b each name without its extension, %d the
// folder shown (`dir`), %% a percent sign. What that makes of the line:
struct Filled {
    std::vector<std::wstring> runs;   // the lines to run: one for each selected item with %f, %n or %b; else the one
    std::wstring error{};             // why it can't run, for the status bar
    bool used = false;                // codes went in
    int plain = 2;                    // the least plain of the values: 2 letters, digits and . _ - : alone, 1 with \ and
                                      // blanks too, 0 more
    std::wstring whole{};             // the drive, share or home folder that a word with a value in it names all of
};
// `names`: the selected items' names in `dir`. `codePage`: the one an older program reads its command line in, the
// system's (fitsCodePage).
Filled fillCodes(const std::wstring& line, const std::wstring& dir, const std::vector<std::wstring>& names,
                 const std::wstring& home, UINT codePage = CP_ACP);
// How much of a shell a program is, which reads its arguments as commands: 0 none, 1 one that takes a "\" as it is (cmd,
// PowerShell, Windows Terminal, a .bat, .cmd or .ps1 file), 2 one that does not (bash, sh, wsl). A value less plain
// than that is not for it (Filled::plain).
int shellOf(const std::wstring& program);
// Whether a program that reads its command line in a code page (CP_ACP: the system's) gets the character as itself.
// Windows hands it the nearest one there is, which for a full-width quote is a plain one, and in Japan a backslash for
// the yen sign: an argument would end where the text shows no end.
bool fitsCodePage(wchar_t c, UINT codePage);
// Whether a text holds a character that does not show where it is asked about: a control character other than a tab,
// or one that turns the writing round (U+202E: "exe.txt" for "txt.exe").
bool hasUnseen(const std::wstring& text);
// The text in rows of `width`, for a box that breaks lines only at blanks (a long path has none).
std::wstring inRows(std::wstring_view text, size_t width);
// The notes' file holds one note or several, a page break (U+000C) between each and the next (5.12). Joined, a page
// break inside a note becomes a blank: it would start another note when the file is read.
std::vector<std::wstring> splitNotes(std::wstring_view text);
std::wstring joinNotes(const std::vector<std::wstring>& notes);
// A note's title, as the file keeps it (5.12): a first line "title: " and the title, before the note's text; an empty
// one too for a note whose own first line starts so, so that line stays its text. Taken off a note read; put on one to
// be written, a line end in the title as a blank. Lines end in CR LF.
std::wstring takeTitle(std::wstring& note);
std::wstring titled(std::wstring title, const std::wstring& text);
// The text without the blanks round it (a CR too: a line of the notes, as their box gives them, ends in one).
std::wstring_view trimmed(std::wstring_view s, const wchar_t* blanks = L" \t\r");
// A note's lines sorted as file names sort (5.12): the lines [from, to) touches, or all when it is empty. `text`'s lines
// end in CR, as the notes' box keeps them. A to Z as Explorer orders names (StrCmpLogicalW: numbers in them by value,
// case aside), blank lines last; Z to A the other way round, blank lines still last. Lines that sort alike keep their
// order.
struct SortedLines {
    size_t from = 0, to = 0;   // the lines' place in `text`, their last line end left out
    std::wstring text;
};
SortedLines sortLines(std::wstring_view text, size_t from, size_t to, bool descending);

// ---------------------------------------------------------------- reading a folder

inline const std::wstring kNoTypeName;   // Item::typeText's ""; a local static would need a guard (winpthreads)

struct Item {
    std::wstring name;    // file name, or "C:\" for a drive
    // Text to show instead of name: a drive's, as Windows names it. A pointer, as type is: an empty string in every
    // item of a folder of 100,000 files cost 1.6 MB more.
    std::shared_ptr<const std::wstring> label;
    // The type name shown, from the shell: the loader fills it (fillTypes), the list what is left. Shared by the items
    // of one type: a copy in each cost 140 bytes an item, 1.4 MB for 10,000. Null while unknown; the shell can name
    // a type "", and that is known.
    std::shared_ptr<const std::wstring> type;
    uint64_t size = 0;
    FILETIME modified{};
    DWORD attrs = 0;
    int icon = -1;        // its type's system image list index (a drive's own), from the loader; -1 while unknown

    bool isDir() const { return (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0; }
    const std::wstring& shown() const { return label ? *label : name; }
    const std::wstring& typeText() const { return type ? *type : kNoTypeName; }   // "" while unknown too
};

enum class SortKey { Name = 0, Modified = 1, Type = 2, Size = 3 };

struct Listing {
    std::wstring path;
    std::vector<Item> items;
    DWORD error = 0;      // Win32 error code, 0 on success
    bool isFile = false;  // with an error: the path exists but is a file
    FILETIME written{};   // the folder's own last write, as it was before the read (folderWritten)
    std::wstring file{};  // the file a tab's read found in the folder's place, in this folder (listTabFolder)
    std::optional<std::pair<SortKey, bool>> sorted{};   // how the items are sorted, if they are: key, ascending
};

// Reads a folder; blocking, so off the UI thread. Once `stop` says true it ends with ERROR_OPERATION_ABORTED.
Listing listFolder(const std::wstring& path, bool showHidden, const std::function<bool()>& stop = nullptr);
// The same for a tab's own folder, which may be a file (qoqdir C:\src\main.cpp): then the folder it is in, with `file`
// naming it, as explorer /select shows it (5.10).
Listing listTabFolder(const std::wstring& path, bool showHidden, const std::function<bool()>& stop = nullptr);
std::vector<std::wstring> driveRoots();   // "C:\" and so on, for the drive letters in use
FILETIME folderWritten(const std::wstring& path);   // the folder's own last-write time (zero if unknown): it changes with its contents

// ---------------------------------------------------------------- sorting and filtering

// Folders always come first; names compare the way Explorer does ("file2" < "file10").
void sortItems(std::vector<Item>& items, SortKey key, bool ascending);

// A filter as typed, made ready for many items: a case-insensitive substring, or a wildcard match when it contains * or
// ?, in one pattern or several separated by ';' ("*.jpg; *.png").
class ItemFilter {
public:
    explicit ItemFilter(const std::wstring& text);
    bool matches(const Item& item);

private:
    std::wstring text_;
    std::vector<std::wstring> patterns_;   // in lower case; none for a plain substring
    std::wstring name_;                    // the item's name in lower case: its room is kept from item to item
};

// After deleting 'rows' (ascending), the row of the item that takes the first one's place, else the one before.
int rowAfterDeleting(const std::vector<int>& rows, int count);

// ---------------------------------------------------------------- text

// What the shell says about a path (or an extension probe with SHGFI_USEFILEATTRIBUTES): none when it fails.
std::optional<SHFILEINFOW> fileInfo(const std::wstring& path, DWORD attrs, UINT flags);
std::string toUtf8(const std::wstring& text);
// A whole number in plain digits, as std::to_wstring writes it: without the printf that pulls in, 12 KB of the exe.
template <class N>
std::wstring digits(N n) {
    static_assert(std::is_integral_v<N>);
    wchar_t text[24], *end = text + 24, *at = end;
    auto u = static_cast<std::make_unsigned_t<N>>(n);
    if constexpr (std::is_signed_v<N>)
        if (n < 0) u = static_cast<std::make_unsigned_t<N>>(0) - u;
    do *--at = wchar_t(L'0' + u % 10); while (u /= 10);
    if constexpr (std::is_signed_v<N>)
        if (n < 0) *--at = L'-';
    return std::wstring(at, end);
}
std::wstring toLower(std::wstring s);
std::wstring extensionOf(const std::wstring& name);  // lower case with the dot, "" if none
bool isShortcut(const std::wstring& name);           // .lnk or .url
std::wstring formatSize(uint64_t bytes);   // "1,234 KB", as in Explorer's Size column
std::wstring byteSize(uint64_t bytes);     // "1.20 MB"
std::wstring formatTime(const FILETIME& ft);
std::wstring errorText(DWORD error);
// An ini file's section as GetPrivateProfileSectionW gives it, "key=value" each ending in a zero: keys in lower case,
// as the file's are matched, and of a key there twice the first. Blanks round both, and quotes round a value, go, as
// GetPrivateProfileStringW drops them.
std::map<std::wstring, std::wstring> parseIniSection(std::wstring_view text);
// The text of an ini file read as bytes, not UTF-16: one saved as UTF-8 with its mark (Notepad's way) as UTF-8, the
// mark dropped, else in the system's code page, as Windows reads it. Read in the code page, the mark would join the
// first section's name, and that section would be lost.
std::wstring iniText(std::string_view bytes);

// ---------------------------------------------------------------- drops

// The keys a folder's drop target is told (5.8): a plain drag that could move files goes on as a right-button drag, so
// Windows asks with its menu (Copy here, Move here...) instead of moving them at once. Ctrl, Shift or Alt held says
// what to do, and a drag that can only copy has nothing to ask.
DWORD dropKeys(DWORD keys, DWORD allowed);
// Why a drop into 'dir' would leave the 'dragged' files where they are (4.8): 'dir' is the folder one of them is in
// (source), or one of them or a folder inside one (itself: a folder can't go into itself). None when it is neither.
enum class DropBack { source, itself };
std::optional<DropBack> dropBack(const std::wstring& dir, const std::vector<std::wstring>& dragged);
