#include "trash.hpp"

#include "space.hpp"
#include "util.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <shellapi.h> // FOF_*, SHQueryRecycleBinW
#include <sherrors.h> // COPYENGINE_E_*
#include <shobjidl.h> // IWYU pragma: keep (IFileOperation, IFileOperationProgressSink, FOFX_*, TSF_*)
#endif

namespace grab::trash {

namespace fs = std::filesystem;

#ifdef _WIN32

namespace {

// What the Shell did with one file, as its progress sink heard it.
struct Heard {
    bool refused = false; // the sink refused it before the delete: Windows wouldn't recycle it
    bool posted = false;  // PostDeleteItem came for it
    HRESULT result = S_OK;
    bool in_bin = false; // PostDeleteItem gave the item Windows made in the Recycle Bin
    fs::path bin;
};

// The progress sink of one file's delete: it refuses the delete when Windows wouldn't recycle the
// file (a drive without a Recycle Bin, a file too big for it), which with no UI would otherwise be
// a delete for good, and notes where in the bin the file went. It lives on the operation's thread,
// as long as the operation; the Shell's references don't own it.
class Sink final : public IFileOperationProgressSink {
public:
    explicit Sink(Heard& heard) : heard_(heard) {}
    Sink(const Sink&) = delete;
    Sink& operator=(const Sink&) = delete;
    Sink(Sink&&) = delete;
    Sink& operator=(Sink&&) = delete;
    ~Sink() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) return E_POINTER;
        if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IFileOperationProgressSink))) {
            *out = static_cast<IFileOperationProgressSink*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override { return --refs_; }

    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD flags, IShellItem* /*item*/) override {
        // Without this flag Windows deletes the file for good (as send2trash also checks).
        if ((flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) == 0) {
            heard_.refused = true;
            return HRESULT_FROM_WIN32(ERROR_CANCELLED);
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD /*flags*/, IShellItem* /*item*/, HRESULT result, IShellItem* created) override {
        heard_.posted = true;
        heard_.result = result;
        // The item Windows made in the bin: none for a file deleted for good.
        if (created != nullptr) {
            heard_.in_bin = true;
            PWSTR name = nullptr;
            if (SUCCEEDED(created->GetDisplayName(SIGDN_FILESYSPATH, &name)) && name != nullptr) {
                heard_.bin = fs::path(name);
                CoTaskMemFree(name);
            }
        }
        return S_OK;
    }

    // The rest: nothing to do.
    HRESULT STDMETHODCALLTYPE StartOperations() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT /*result*/) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD /*flags*/, IShellItem* /*item*/, LPCWSTR /*name*/) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD /*flags*/, IShellItem* /*item*/, LPCWSTR /*name*/, HRESULT /*result*/,
                                             IShellItem* /*created*/) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD /*flags*/, IShellItem* /*item*/, IShellItem* /*folder*/, LPCWSTR /*name*/) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD /*flags*/, IShellItem* /*item*/, IShellItem* /*folder*/, LPCWSTR /*name*/,
                                           HRESULT /*result*/, IShellItem* /*created*/) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD /*flags*/, IShellItem* /*item*/, IShellItem* /*folder*/, LPCWSTR /*name*/) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD /*flags*/, IShellItem* /*item*/, IShellItem* /*folder*/, LPCWSTR /*name*/,
                                           HRESULT /*result*/, IShellItem* /*created*/) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD /*flags*/, IShellItem* /*folder*/, LPCWSTR /*name*/) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD /*flags*/, IShellItem* /*folder*/, LPCWSTR /*name*/, LPCWSTR /*template*/,
                                          DWORD /*attributes*/, HRESULT /*result*/, IShellItem* /*created*/) override {
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT /*total*/, UINT /*done*/) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResetTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE PauseTimer() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE ResumeTimer() override { return S_OK; }

private:
    Heard& heard_;
    ULONG refs_ = 1;
};

// A COM pointer, released when it goes.
template <class T>
struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    Com(Com&&) = delete;
    Com& operator=(Com&&) = delete;
    ~Com() {
        if (p != nullptr) p->Release();
    }
};

// The system's words for a failed HRESULT, without their last full stop. The Shell's copy engine
// gives its own codes for the common cases: they read as Windows' plain words.
std::string words_of(HRESULT result) {
    unsigned long code = 0;
    if (HRESULT_FACILITY(result) == FACILITY_WIN32) code = static_cast<unsigned long>(HRESULT_CODE(result));
    else if (result == COPYENGINE_E_SHARING_VIOLATION_SRC) code = ERROR_SHARING_VIOLATION;
    else if (result == COPYENGINE_E_ACCESS_DENIED_SRC) code = ERROR_ACCESS_DENIED;
    else if (result == COPYENGINE_E_PATH_TOO_DEEP_SRC) code = ERROR_FILENAME_EXCED_RANGE;
    if (code == 0) return std::format("the Recycle Bin call failed (0x{:08X})", static_cast<unsigned long>(result));
    std::string words = util::error_message(code);
    while (!words.empty() && (words.back() == '.' || words.back() == ' ')) words.pop_back();
    return words;
}

// Whether the drive `file` is on has a Recycle Bin at all.
bool has_bin(const fs::path& file) {
    std::error_code ec;
    const fs::path root = fs::absolute(file, ec).root_path();
    SHQUERYRBINFO info{};
    info.cbSize = sizeof(info);
    return SHQueryRecycleBinW(root.c_str(), &info) == S_OK;
}

// The volume `file` is on, as Windows names it ("\\?\Volume{GUID}\"); "" when it can't tell.
std::wstring volume_of(const fs::path& file) {
    std::error_code ec;
    const fs::path full = fs::absolute(file, ec);
    std::array<wchar_t, MAX_PATH + 1> mount{};
    if (!GetVolumePathNameW((ec ? file : full).c_str(), mount.data(), static_cast<DWORD>(mount.size()))) return {};
    std::array<wchar_t, 64> volume{};
    if (!GetVolumeNameForVolumeMountPointW(mount.data(), volume.data(), static_cast<DWORD>(volume.size()))) return {};
    return volume.data();
}

// One DWORD of the Recycle Bin's settings for `volume`, as Explorer keeps them for this user
// (BitBucket\Volume\{GUID}), read only: MaxCapacity (in MB) and NukeOnDelete.
std::optional<DWORD> bin_setting(std::wstring_view volume, const wchar_t* name) {
    const auto open = volume.find(L'{');
    const auto close = volume.find(L'}');
    if (open == std::wstring_view::npos || close == std::wstring_view::npos || close < open) return std::nullopt;
    const std::wstring key = std::wstring(LR"(Software\Microsoft\Windows\CurrentVersion\Explorer\BitBucket\Volume\)") +
                             std::wstring(volume.substr(open, close - open + 1));
    DWORD value = 0;
    DWORD size = sizeof(value);
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) return std::nullopt;
    return value;
}

// Why the files of one volume (`bytes` in all, the first `file`) can't all go to its Recycle Bin;
// nullopt when they can (detail::bin_room's rule on what Windows says of the drive).
std::optional<Gone> no_room(const fs::path& file, std::wstring_view volume, std::uint64_t bytes) {
    const bool bin = has_bin(file);
    return detail::bin_room(detail::Bin{.has_bin = bin,
                                .volume_known = !volume.empty(),
                                .max_capacity_mb = bin && !volume.empty() ? bin_setting(volume, L"MaxCapacity") : std::nullopt,
                                .nuke_on_delete = bin && !volume.empty() ? bin_setting(volume, L"NukeOnDelete") : std::nullopt},
                            bytes, space::drive_of(file));
}

// recycle's work, on a thread with COM: one IFileOperation for every file, each with its own sink.
void recycle_on_this_thread(std::span<const fs::path> files, std::vector<Gone>& out, std::vector<Heard>& heard) {
    // The sinks before the operation: it holds references to them until it is released, so they
    // must outlive it.
    std::vector<std::unique_ptr<Sink>> sinks;
    sinks.reserve(files.size());
    Com<IFileOperation> op;
    if (const HRESULT made = CoCreateInstance(__uuidof(FileOperation), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&op.p)); FAILED(made)) {
        for (auto& g : out) g.why = words_of(made);
        return;
    }
    // No UI at all, to the Recycle Bin. With no UI Windows would delete for good what it can't
    // recycle: the sinks refuse that.
    if (const HRESULT set = op.p->SetOperationFlags(FOF_NO_UI | FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE); FAILED(set)) {
        for (auto& g : out) g.why = words_of(set);
        return;
    }
    bool any = false;
    for (std::size_t i = 0; i < files.size(); ++i) {
        Com<IShellItem> item;
        std::error_code ec;
        const fs::path full = fs::absolute(files[i], ec);
        if (const HRESULT found = SHCreateItemFromParsingName((ec ? files[i] : full).c_str(), nullptr, IID_PPV_ARGS(&item.p));
            FAILED(found)) {
            out[i].why = words_of(found);
            continue;
        }
        sinks.push_back(std::make_unique<Sink>(heard[i]));
        if (const HRESULT added = op.p->DeleteItem(item.p, sinks.back().get()); FAILED(added)) {
            out[i].why = words_of(added);
            continue;
        }
        any = true;
    }
    // Its result says only that something didn't go: each file's sink says what.
    if (any) static_cast<void>(op.p->PerformOperations());
}

// The Shell's part of recycle, for the files at `asked` of `files`: out[i] for each.
void recycle_by_shell(std::span<const fs::path> files, const std::vector<std::size_t>& asked, std::vector<Gone>& out) {
    if (asked.empty()) return;
    std::vector<fs::path> going;
    std::vector<Gone> going_out(asked.size(), Gone{.stayed = Stayed::failed, .why = {}, .bin = {}});
    std::vector<Heard> heard(asked.size());
    for (const auto i : asked) going.push_back(files[i]);
    std::exception_ptr thrown;
    // IFileOperation wants a single-threaded apartment: a thread of its own, whatever the caller's is.
    std::thread([&] {
        try {
            const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            if (FAILED(init)) {
                for (auto& g : going_out) g.why = words_of(init);
                return;
            }
            recycle_on_this_thread(going, going_out, heard);
            CoUninitialize();
        } catch (...) {
            thrown = std::current_exception();
        }
    }).join();
    if (thrown) std::rethrow_exception(thrown);
    for (std::size_t k = 0; k < asked.size(); ++k) {
        Gone& g = out[asked[k]];
        g = going_out[k];
        const fs::path& file = going[k];
        const Heard& h = heard[k];
        std::error_code ec;
        const bool there = fs::exists(fs::symlink_status(file, ec));
        if (!there) {
            // Gone: into the bin, or (when Windows named no place in it) deleted for good after all.
            g = h.in_bin ? Gone{.stayed = Stayed::no, .why = {}, .bin = h.bin}
                         : Gone{.stayed = Stayed::no, .why = "Windows deleted it for good, not to the Recycle Bin", .bin = {}};
        } else if (h.refused) {
            g = Gone{.stayed = has_bin(file) ? Stayed::too_big : Stayed::no_bin, .why = {}, .bin = {}};
        } else if (h.posted && FAILED(h.result)) {
            g.why = words_of(h.result);
        } else if (g.why.empty()) {
            g.why = "the Recycle Bin call left it where it is";
        }
    }
}

} // namespace

std::vector<Gone> recycle(std::span<const fs::path> files) {
    std::vector<Gone> out(files.size(), Gone{.stayed = Stayed::failed, .why = {}, .bin = {}});
    // Per volume: the files go to the Shell only when its bin can take every one of them.
    std::map<std::wstring, std::vector<std::size_t>> by_volume;
    for (std::size_t i = 0; i < files.size(); ++i) by_volume[volume_of(files[i])].push_back(i);
    std::vector<std::size_t> asked;
    for (const auto& [volume, on] : by_volume) {
        std::uint64_t bytes = 0;
        for (const auto i : on) {
            std::error_code ec;
            const auto size = fs::file_size(files[i], ec);
            if (!ec) bytes += size;
        }
        if (const auto stays = no_room(files[on.front()], volume, bytes)) {
            for (const auto i : on) out[i] = *stays;
            continue;
        }
        asked.insert(asked.end(), on.begin(), on.end());
    }
    std::ranges::sort(asked);
    recycle_by_shell(files, asked, out);
    return out;
}

std::vector<Gone> detail::recycle_unchecked(std::span<const fs::path> files) {
    std::vector<Gone> out(files.size(), Gone{.stayed = Stayed::failed, .why = {}, .bin = {}});
    std::vector<std::size_t> asked(files.size());
    for (std::size_t i = 0; i < files.size(); ++i) asked[i] = i;
    recycle_by_shell(files, asked, out);
    return out;
}

std::vector<Gone> remove(std::span<const fs::path> files) {
    std::vector<Gone> out;
    out.reserve(files.size());
    for (const auto& f : files) {
        if (DeleteFileW(f.c_str())) out.push_back(Gone{.stayed = Stayed::no, .why = {}, .bin = {}});
        else out.push_back(Gone{.stayed = Stayed::failed, .why = words_of(HRESULT_FROM_WIN32(GetLastError())), .bin = {}});
    }
    return out;
}

#else

std::vector<Gone> recycle(std::span<const fs::path> files) {
    return std::vector<Gone>(files.size(), Gone{.stayed = Stayed::no_bin, .why = {}, .bin = {}});
}

std::vector<Gone> detail::recycle_unchecked(std::span<const fs::path> files) {
    return recycle(files);
}

std::vector<Gone> remove(std::span<const fs::path> files) {
    std::vector<Gone> out;
    out.reserve(files.size());
    for (const auto& f : files) {
        std::error_code ec;
        if (fs::remove(f, ec)) out.push_back(Gone{.stayed = Stayed::no, .why = {}, .bin = {}});
        else out.push_back(Gone{.stayed = Stayed::failed, .why = ec ? ec.message() : "it isn't there", .bin = {}});
    }
    return out;
}

#endif

std::optional<Gone> detail::bin_room(const Bin& bin, std::uint64_t bytes, const std::string& drive) {
    // Windows doesn't tell the progress sink about a file too big for the bin: with no UI it deletes
    // it for good (measured). So the bin's room is read first, and when it can't be read, nothing goes.
    if (!bin.has_bin) return Gone{.stayed = Stayed::no_bin, .why = {}, .bin = {}};
    if (!bin.volume_known) return Gone{.stayed = Stayed::failed, .why = std::format("grab can't tell which drive {} is", drive), .bin = {}};
    if (!bin.max_capacity_mb) {
        return Gone{.stayed = Stayed::failed, .why = std::format("grab can't tell how much {}'s Recycle Bin holds", drive), .bin = {}};
    }
    if (bin.nuke_on_delete.value_or(0) != 0) {
        return Gone{.stayed = Stayed::failed, .why = std::format("{}'s Recycle Bin is set to delete files at once", drive), .bin = {}};
    }
    // All of them must fit: each one recycled could push an earlier one out of a full bin.
    if (bytes > std::uint64_t{*bin.max_capacity_mb} << 20U) return Gone{.stayed = Stayed::too_big, .why = {}, .bin = {}};
    return std::nullopt;
}

std::string stayed_words(const Gone& gone, const std::string& drive) {
    switch (gone.stayed) {
    case Stayed::no: return {};
    case Stayed::no_bin: return std::format("{} has no Recycle Bin", drive);
    case Stayed::too_big: return std::format("it doesn't fit in {}'s Recycle Bin", drive);
    case Stayed::failed: break;
    }
    return gone.why;
}

} // namespace grab::trash
