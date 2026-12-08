// Picked items (5.13): files picked in any folders, kept by their shell IDs while the window is open, and moved or
// copied into the folder shown with Windows' copy engine.
#include "parts.h"

#include "shell.h"

#include <set>

// What Pick gives: each item once, kept by its shell ID.
void App::pick(IDataObject* data) {
    std::vector<std::wstring> names;
    std::vector<Pidl> ids = itemIds(data, names);
    std::set<std::wstring> held;
    for (const PickedItem& item : picked_) held.insert(toLower(item.name));
    for (size_t i = 0; i < ids.size(); ++i)
        if (held.insert(toLower(names[i])).second) picked_.push_back({std::move(ids[i]), std::move(names[i])});
    showPicked();
}

// Move picked items here, Copy picked items here: into 'dir', the folder shown when it was chosen, if it is shown still
// (a load can land while a menu is open). Windows' copy engine does it on a worker, as it deletes (4.7): the window
// keeps answering for a big folder, and an item on a server that stopped answering holds only the worker. Done, what
// it put is picked no more (WM_APP_PUT); given up (Cancel or Skip), they stay picked.
void App::putPicked(bool move, const std::wstring& dir) {
    if (picked_.empty() || putting_ || dir.empty() || !list_.shows(dir) || refused(dir) || !reaches(dir)) return;
    auto ids = std::make_shared<std::vector<Pidl>>();   // the worker's own copies
    std::vector<std::wstring> names;
    for (const PickedItem& item : picked_) {
        ids->emplace_back(ILCloneFull(item.id.get()));
        names.push_back(item.name);
    }
    putting_ = true;
    inBackground([wnd = wnd_, ids, names, dir, move, hold = holdProcess()] {
        std::vector<PCIDLIST_ABSOLUTE> raw;
        for (const Pidl& id : *ids) raw.push_back(id.get());
        bool done = putItems(wnd, raw, dir, move);
        post(wnd, WM_APP_PUT, done, std::make_unique<PutDone>(PutDone{names}));
    });
}

void App::clearPicked() {
    picked_.clear();
    showPicked();
}

void App::showPicked() {
    layout();   // which gives the status bar its right end, or takes it away
    std::wstring count = std::to_wstring(picked_.size()) + (picked_.size() == 1 ? L" item picked" : L" items picked");
    if (!picked_.empty()) SendMessageW(status_, SB_SETTEXTW, 2, reinterpret_cast<LPARAM>(count.c_str()));
}

// A click on "3 items picked": what can be done with them.
void App::pickedMenu(POINT screenPt) {
    const std::wstring dir = list_.dir();   // "here", as the menu opens: a load can land while it is up
    Menu menu(CreatePopupMenu());
    UINT put = putting_ ? MF_GRAYED : MF_STRING;   // one Move or Copy at a time
    AppendMenuW(menu.get(), put, 1001, L"Move here");
    AppendMenuW(menu.get(), put, 1002, L"Copy here");
    AppendMenuW(menu.get(), MF_STRING, 1003, L"Clear picked items");
    pickedChoice(UINT(TrackPopupMenuEx(menu.get(), TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, wnd_, nullptr)),
                 dir);
}

void App::pickedChoice(UINT id, const std::wstring& dir) {
    if (id == 1001 || id == 1002) putPicked(id == 1001, dir);
    else if (id == 1003) clearPicked();
}
