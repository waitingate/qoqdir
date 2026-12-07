// The file list (filelist.h): the virtual ListView's rows, sorting, filtering and selection.
#include "filelist.h"

#include "shell.h"

#include <windowsx.h>

#include <algorithm>
#include <unordered_set>

namespace {
const wchar_t* const kColumns[] = {L"Name", L"Date modified", L"Type", L"Size"};
constexpr int kColumnCount = 4;

// The strip in front of the rows, an icon wide, is empty space, as is the space below the last row: pressed there,
// the mouse draws Windows' box that picks the files it touches, and over it, it lights no row (5.4). It is a frame
// the list gets left of its rows and its column header, so "Name" stays over the icons; the mouse there is the
// list's, left of all its rows. The rows' lines run through it (`line`, their colour), drawn again with the rows,
// so they scroll with them.
// A row past its name is the row to a click, as all of it is, but a drag from there draws the box too, from where it
// was pressed, as in Explorer. Windows starts its box only on empty space: for that press the rows are their names
// alone, as they are without whole-row selection, and the box's start (LVN_MARQUEEBEGIN, App) makes them whole again,
// so that it picks the rows it touches anywhere. Only a press the mouse really holds is watched for a drag
// (DragDetect would wait for the mouse otherwise).
LRESULT CALLBACK stripProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR line) {
    if (msg == WM_LBUTTONDOWN && GetKeyState(VK_LBUTTON) < 0) {
        LVHITTESTINFO hit{};
        hit.pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (ListView_SubItemHitTest(h, &hit) >= 0 && hit.iSubItem > 0) {
            POINT screen = hit.pt;
            ClientToScreen(h, &screen);
            if (!DragDetect(h, screen)) {
                PostMessageW(h, WM_LBUTTONUP, wp & ~MK_LBUTTON, lp);   // the release DragDetect took, for the list
            } else {
                ListView_SetExtendedListViewStyleEx(h, LVS_EX_FULLROWSELECT, 0);
                LRESULT r = DefSubclassProc(h, msg, wp, lp);
                ListView_SetExtendedListViewStyleEx(h, LVS_EX_FULLROWSELECT, LVS_EX_FULLROWSELECT);   // had no box begun
                return r;
            }
        }
    }
    LRESULT r = DefSubclassProc(h, msg, wp, lp);
    int strip = GetSystemMetrics(SM_CXSMICON);
    if (msg == WM_NCCALCSIZE) reinterpret_cast<RECT*>(lp)->left += strip;   // either way the client area comes first
    if (msg == WM_NCHITTEST && r == HTNOWHERE) r = HTCLIENT;
    if (msg == WM_NCPAINT || msg == WM_PAINT) {   // the list's colour, beside its header too, and the lines
        // In two calls: each call on the window costs ~15 us, and a smooth scroll draws the strip at each of its steps.
        // The rows are all as high as the top one.
        RECT all{}, row{};
        GetWindowRect(h, &all);
        LONG height = all.bottom - all.top;
        HDC dc = GetWindowDC(h);
        RECT whole{0, 0, strip, height};
        SetDCBrushColor(dc, ListView_GetBkColor(h));
        FillRect(dc, &whole, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        COLORREF color = *reinterpret_cast<const COLORREF*>(line);
        std::vector<POINT> ends;
        int i = ListView_GetTopIndex(h), rows = ListView_GetItemCount(h);
        if (color != CLR_NONE && i < rows && ListView_GetItemRect(h, i, &row, LVIR_BOUNDS))
            for (LONG bottom = row.bottom, pitch = bottom - row.top; pitch > 0 && i < rows && bottom - pitch < height;
                 bottom += pitch, ++i)
                ends.insert(ends.end(), {POINT{0, bottom - 1}, POINT{strip, bottom - 1}});
        if (!ends.empty()) {
            std::vector<DWORD> twos(ends.size() / 2, 2);   // a line from each pair of ends
            HGDIOBJ old = SelectObject(dc, GetStockObject(DC_PEN));
            SetDCPenColor(dc, color);
            PolyPolyline(dc, ends.data(), twos.data(), DWORD(twos.size()));
            SelectObject(dc, old);
        }
        ReleaseDC(h, dc);
    }
    return r;
}
}  // namespace

// ---------------------------------------------------------------- contents

void FileList::create(HWND parent, int id, UINT askMsg, UINT iconMsg) {
    parent_ = parent;
    askMsg_ = askMsg;
    iconMsg_ = iconMsg;
    lv_ = CreateWindowExW(0, WC_LISTVIEWW, L"",
                          WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_OWNERDATA | LVS_SHOWSELALWAYS |
                              LVS_EDITLABELS | LVS_SHAREIMAGELISTS,
                          0, 0, 0, 0, parent, reinterpret_cast<HMENU>(INT_PTR(id)), GetModuleHandleW(nullptr), nullptr);
    ListView_SetExtendedListViewStyle(lv_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    ListView_SetCallbackMask(lv_, LVIS_DROPHILITED);   // the drop highlight is kept here (dropFolder)
    setTheme(lv_, L"Explorer", nullptr);
    SetWindowSubclass(lv_, stripProc, 1, reinterpret_cast<DWORD_PTR>(&lineColor_));
    ListView_SetImageList(lv_, systemImageList(), LVSIL_SMALL);   // Windows' own icons, shared with the tree
    for (int i = 0; i < kColumnCount; ++i) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
        col.fmt = i == 3 ? LVCFMT_RIGHT : LVCFMT_LEFT;
        col.cx = 100;
        col.pszText = const_cast<wchar_t*>(kColumns[i]);
        ListView_InsertColumn(lv_, i, &col);
    }
    showSortArrow();
}

void FileList::setListing(Listing&& listing) {
    update(false, [&] {
        // A refresh keeps the icons it has, so rows don't flash their type's, and asks for those drawn again: a
        // program replaced by another gets its new icon. Another folder starts with none.
        bool sameFolder = samePath(listing.path, dir_);
        if (!sameFolder) ownIcons_.clear();
        if (!sameFolder || !shown_) ++visit_;
        asked_.clear();
        wanted_.clear();
        dir_ = std::move(listing.path);
        shown_ = true;
        items_ = std::move(listing.items);
        for (Item& it : items_)   // cached per extension, so this is quick; lets Type sort by what is shown
            if (!it.type) it.type = sharedTypeName(it);
        // Its read's worker sorted it, unless the sort has changed since.
        if (listing.sorted != std::pair(key_, asc_)) {
            ++arrivalSorts_;
            sortItems(items_, key_, asc_);
        }
    });
}

void FileList::clear() {
    setListing(Listing{});
    shown_ = false;
    ++visit_;
}

void FileList::wantIcon(const std::wstring& name) {
    if (!asked_.insert(name).second) return;
    wanted_.push_back(name);
    if (!std::exchange(askPosted_, true)) PostMessageW(parent_, askMsg_, 0, 0);   // once the list is drawn
}

// One read at a time for the folder shown, so scrolling asks for a screenful after another, not for each row; a read
// out for another folder doesn't hold this one up (it may be on a server that is off).
void FileList::readWantedIcons() {
    askPosted_ = false;
    if (wanted_.empty() || (readingFor_ && samePath(*readingFor_, dir_))) return;
    readingFor_ = dir_;
    inBackground([parent = parent_, msg = iconMsg_, dir = dir_, names = std::exchange(wanted_, {})] {
        post(parent, msg, 0, std::make_unique<IconBatch>(readOwnIcons(dir, names)));
    });
}

// A late batch for a folder no longer shown is of no use; the map never outgrows the folder shown.
void FileList::setIcons(const IconBatch& batch) {
    if (readingFor_ && samePath(*readingFor_, batch.dir)) readingFor_.reset();
    if (shows(batch.dir)) {
        for (const auto& [name, icon] : batch.icons) ownIcons_[name] = icon;
        InvalidateRect(lv_, nullptr, FALSE);
    }
    readWantedIcons();   // rows drawn meanwhile
}

void FileList::setFilter(std::wstring filter) {
    if (filter == filter_) return;
    update(true, [&] { filter_ = filter; });
}

void FileList::setShowHidden(bool show) {
    update(true, [&] { showHidden_ = show; });
}

void FileList::setSort(SortKey key, bool ascending) {
    update(true, [&] {
        key_ = key;
        asc_ = ascending;
        sortItems(items_, key_, asc_);
    });
    showSortArrow();
}

void FileList::update(bool keepSelection, const std::function<void()>& change) {
    std::vector<std::wstring> names;
    std::wstring focus;
    if (keepSelection) {
        names = selectedNames();
        focus = focusedName();
    }
    // The edit box knows a row, not a file: close it before rows move, or Enter renames whatever lands there. This
    // keeps the typed name, as Enter does: only Esc drops it.
    if (renaming()) ListView_CancelEditLabel(lv_);
    // Rebuild view_ before any ListView call: those can ask for a row's text at once.
    change();
    view_.clear();
    total_ = 0;
    ItemFilter filter(filter_);
    for (int i = 0; i < int(items_.size()); ++i) {
        if (!showHidden_ && (items_[i].attrs & FILE_ATTRIBUTE_HIDDEN)) continue;
        ++total_;
        if (filter.matches(items_[i])) view_.push_back(i);
    }
    // A drop's lit row is a row, not a file: the next move over the list works it out again (dropFolder).
    overRow_ = -1;
    dropFolder_.reset();
    dropLit_ = false;
    ListView_SetItemState(lv_, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemCountEx(lv_, int(view_.size()), LVSICF_NOSCROLL);
    InvalidateRect(lv_, nullptr, FALSE);
    select(names, focus);
    // select() left the focus on a row; the old scroll position may be past the end.
    ensureVisible(focused());
}

// ---------------------------------------------------------------- what is shown

bool FileList::opensHere(const std::wstring& name) const {
    bool link = extensionOf(name) == L".lnk";
    return std::any_of(items_.begin(), items_.end(), [&](const Item& it) {
        return (it.isDir() || link) && samePath(it.name, name);
    });
}

std::vector<std::wstring> FileList::treeNames() const {
    std::vector<std::wstring> names;
    for (const Item& it : items_)
        if ((it.isDir() || isShortcut(it.name)) && !(it.attrs & FILE_ATTRIBUTE_HIDDEN)) names.push_back(it.name);
    std::sort(names.begin(), names.end());
    return names;
}

int FileList::iconOf(const Item& it) const {
    if (hasOwnIcon(it)) {
        auto found = ownIcons_.find(it.name);
        if (found != ownIcons_.end()) return found->second;
    }
    // The loader's answer for its type: asked here, a type's icon handler could hang the window as it draws (4.1).
    return it.icon >= 0 ? it.icon : typeIcon(it);
}

std::vector<int> FileList::selection() const {
    std::vector<int> rows;
    // None or all need no walk over the rows, a message for each: all is common (Ctrl+A).
    int selected = int(ListView_GetSelectedCount(lv_)), items = ListView_GetItemCount(lv_);
    if (selected == 0) return rows;
    if (selected == items && items <= count()) {
        rows.reserve(size_t(items));
        for (int i = 0; i < items; ++i) rows.push_back(i);
        return rows;
    }
    for (int i = ListView_GetNextItem(lv_, -1, LVNI_SELECTED); i >= 0; i = ListView_GetNextItem(lv_, i, LVNI_SELECTED))
        if (i < count()) rows.push_back(i);
    return rows;
}

std::vector<Item> FileList::selectedItems() const {
    std::vector<Item> items;
    for (int row : selection()) items.push_back(at(row));
    return items;
}

std::vector<std::wstring> FileList::selectedNames() const {
    std::vector<std::wstring> names;
    for (int row : selection()) names.push_back(at(row).name);
    return names;
}

int FileList::focused() const {
    int row = ListView_GetNextItem(lv_, -1, LVNI_FOCUSED);
    return row < count() ? row : -1;
}

std::wstring FileList::focusedName() const {
    int row = focused();
    return row >= 0 ? at(row).name : L"";
}

// ---------------------------------------------------------------- selection and scrolling

int FileList::select(const std::vector<std::wstring>& names, const std::wstring& focus) {
    ListView_SetItemState(lv_, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    int found = -1;
    if (!names.empty() || !focus.empty()) {
        // A wanted name takes its own exact-case row when the listing has one, so in a case-sensitive folder (WSL
        // makes them) "readme" and "README" each take only their own, not both. A name no row matches exactly falls
        // back to case-insensitive, needed for the folder you came from when its letter case differs (go up). One pass
        // over the rows: with all of 10,000 selected (Ctrl+A, then a sort), a pass for each name is 10,000 of them.
        // Views of the names and of the items' own, which outlive the call: no copy of each name.
        std::unordered_set<std::wstring_view> wanted(names.begin(), names.end()), exact;
        std::unordered_set<std::wstring> loose;
        for (int row = 0; row < count(); ++row)
            if (wanted.count(at(row).name)) exact.insert(at(row).name);
        for (const std::wstring& n : names)
            if (!exact.count(n)) loose.insert(toLower(n));
        std::wstring focusLower = toLower(focus);
        std::vector<int> rows;
        for (int row = 0; row < count(); ++row) {
            const std::wstring& name = at(row).name;
            // Most selections have no name to match loosely, and lowering every name costs a copy each.
            if (exact.count(name) || (!loose.empty() && loose.count(toLower(name)))) rows.push_back(row);
            if (found < 0 && name == focus) found = row;                   // exact focus first
        }
        if (found < 0 && !focus.empty())                                  // then case-insensitive
            for (int row = 0; row < count() && found < 0; ++row)
                if (toLower(at(row).name) == focusLower) found = row;
        // All of them (Ctrl+A, then a sort or a filter key) in one message, not one per row and its notification.
        if (!rows.empty() && int(rows.size()) == count()) selectAll();
        else for (int row : rows) ListView_SetItemState(lv_, row, LVIS_SELECTED, LVIS_SELECTED);
    }
    focusRow(found >= 0 ? found : 0);   // something always has keyboard focus, so arrow keys work right away
    return found;
}

int FileList::focusRow(int row) {
    if (row < 0 || row >= count()) return -1;
    ListView_SetItemState(lv_, -1, 0, LVIS_FOCUSED);
    ListView_SetItemState(lv_, row, LVIS_FOCUSED, LVIS_FOCUSED);
    ListView_SetSelectionMark(lv_, row);
    return row;
}

void FileList::selectAll() {
    ListView_SetItemState(lv_, -1, LVIS_SELECTED, LVIS_SELECTED);
}

int FileList::topRow() const { return ListView_GetTopIndex(lv_); }

void FileList::scrollToRow(int row) {
    if (row < 0 || count() == 0) return;
    RECT r{};
    if (!ListView_GetItemRect(lv_, 0, &r, LVIR_BOUNDS)) return;
    ListView_Scroll(lv_, 0, (row - topRow()) * (r.bottom - r.top));
}

void FileList::ensureVisible(int row) {
    if (row >= 0 && row < count()) ListView_EnsureVisible(lv_, row, FALSE);
}

// ---------------------------------------------------------------- renaming and columns

void FileList::rename(int row) {
    if (row < 0 || row >= count() || dir_.empty()) return;
    SetFocus(lv_);
    ListView_EditLabel(lv_, row);
}

bool FileList::renaming() const { return ListView_GetEditControl(lv_) != nullptr; }

void FileList::dropRename() {
    if (HWND box = ListView_GetEditControl(lv_)) SendMessageW(box, WM_KEYDOWN, VK_ESCAPE, 0);
}

std::vector<int> FileList::columnWidths() const {
    std::vector<int> w;
    for (int i = 0; i < kColumnCount; ++i) w.push_back(ListView_GetColumnWidth(lv_, i));
    return w;
}

void FileList::setColumnWidths(const std::vector<int>& widths) {
    for (int i = 0; i < kColumnCount && i < int(widths.size()); ++i) ListView_SetColumnWidth(lv_, i, widths[i]);
}

void FileList::showSortArrow() {
    HWND header = ListView_GetHeader(lv_);
    for (int i = 0; i < kColumnCount; ++i) {
        HDITEMW hd{};
        hd.mask = HDI_FORMAT;
        Header_GetItem(header, i, &hd);
        hd.fmt &= ~(HDF_SORTUP | HDF_SORTDOWN);
        if (i == int(key_)) hd.fmt |= asc_ ? HDF_SORTUP : HDF_SORTDOWN;
        Header_SetItem(header, i, &hd);
    }
}

void FileList::setLineColor(COLORREF color) {
    lineColor_ = color;
    InvalidateRect(lv_, nullptr, FALSE);
}

// ---------------------------------------------------------------- drops

int FileList::rowAt(POINT screenPt) const {
    LVHITTESTINFO hit{};
    hit.pt = screenPt;
    ScreenToClient(lv_, &hit.pt);
    RECT r{};
    if (HWND header = ListView_GetHeader(lv_); header && IsWindowVisible(header) && GetWindowRect(header, &r)) {
        POINT below{r.left, r.bottom};
        ScreenToClient(lv_, &below);
        if (hit.pt.y < below.y) return -1;
    }
    int row = ListView_HitTest(lv_, &hit);
    return row < count() ? row : -1;
}

std::optional<std::wstring> FileList::dropFolder(const POINT* screenPt, const std::vector<std::wstring>& dragged) {
    int row = screenPt && localFolder(dir_, false) ? rowAt(*screenPt) : -1;
    if (row != overRow_) {   // a new row: what it takes is worked out once, as the tree does for a node
        int lit = litRow();
        overRow_ = row;
        dropFolder_.reset();
        if (row >= 0 && at(row).isDir()) dropFolder_ = pathAt(row);
        else if (row >= 0 && isShortcut(at(row).name)) dropFolder_ = localFolder(pathAt(row), true);
        dropLit_ = dropFolder_ && !dropBack(*dropFolder_, dragged);
        for (int r : {lit, litRow()})
            if (r >= 0) ListView_RedrawItems(lv_, r, r);
        UpdateWindow(lv_);
    }
    return dropFolder_;
}

// ---------------------------------------------------------------- notifications

bool FileList::onNotify(NMHDR* nm, LRESULT* result) {
    switch (nm->code) {
    case LVN_GETDISPINFOW: {
        LVITEMW& lvi = reinterpret_cast<NMLVDISPINFOW*>(nm)->item;
        if (lvi.iItem < 0 || lvi.iItem >= count()) return true;
        const Item& it = at(lvi.iItem);
        if ((lvi.mask & LVIF_TEXT) && lvi.pszText && lvi.cchTextMax > 0) {
            std::wstring text;
            switch (lvi.iSubItem) {
            case 0: text = it.shown(); break;
            case 1: text = formatTime(it.modified); break;
            case 2: text = it.typeText(); break;
            case 3: if (!it.isDir()) text = formatSize(it.size); break;
            }
            lstrcpynW(lvi.pszText, text.c_str(), lvi.cchTextMax);
        }
        if (lvi.mask & LVIF_IMAGE) {   // not stored in the item: a file's own icon may come later
            lvi.iImage = iconOf(it);
            if (hasOwnIcon(it)) wantIcon(it.name);
        }
        // The drop highlight, the one state kept here (the callback mask): a virtual list keeps no other.
        if (lvi.mask & LVIF_STATE) lvi.state = lvi.iItem == litRow() ? LVIS_DROPHILITED : 0;
        return true;
    }
    case LVN_COLUMNCLICK: {
        auto key = SortKey(reinterpret_cast<NMLISTVIEW*>(nm)->iSubItem);
        // Names and types read best A-Z; dates and sizes newest/largest first.
        bool asc = key == key_ ? !asc_ : (key == SortKey::Name || key == SortKey::Type);
        setSort(key, asc);
        return true;
    }
    case LVN_BEGINLABELEDITW: {
        int row = reinterpret_cast<NMLVDISPINFOW*>(nm)->item.iItem;
        if (dir_.empty() || row < 0 || row >= count()) {
            *result = TRUE;   // drives cannot be renamed here
            return true;
        }
        // Select the name without its extension, like Explorer.
        const Item& it = at(row);
        size_t dot = it.isDir() ? std::wstring::npos : it.name.find_last_of(L'.');
        if (dot != std::wstring::npos && dot > 0)
            PostMessageW(ListView_GetEditControl(lv_), EM_SETSEL, 0, LPARAM(dot));
        *result = FALSE;
        return true;
    }
    case NM_CUSTOMDRAW: {
        // A pale line under each row, so the eye can follow it across the columns (5.2), drawn once the row is: not
        // under a selected, focused or hot row, or one a drag lights up, whose own frame marks it. Rows that aren't
        // there get none. The focused row has its frame only while keyboard cues show: Windows hides them until a
        // key is pressed.
        auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(nm);
        *result = CDRF_DODEFAULT;
        if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) *result = CDRF_NOTIFYITEMDRAW;
        if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) *result = CDRF_NOTIFYPOSTPAINT;
        if (cd->nmcd.dwDrawStage == CDDS_ITEMPOSTPAINT && lineColor_ != CLR_NONE) {
            int row = int(cd->nmcd.dwItemSpec);
            UINT state = cd->nmcd.uItemState;
            bool focusFrame = (state & CDIS_FOCUS) && (state & CDIS_SHOWKEYBOARDCUES);
            bool framed = focusFrame || (state & CDIS_HOT) || ListView_GetItemState(lv_, row, LVIS_SELECTED) ||
                          row == litRow();
            RECT r{};
            if (!framed && ListView_GetItemRect(lv_, row, &r, LVIR_BOUNDS)) {
                r.top = r.bottom - 1;
                COLORREF old = SetDCBrushColor(cd->nmcd.hdc, lineColor_);
                FillRect(cd->nmcd.hdc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                SetDCBrushColor(cd->nmcd.hdc, old);
            }
        }
        return true;
    }
    case LVN_ODFINDITEMW:
        *result = -1;   // typing goes to the filter box instead
        return true;
    }
    return false;
}
