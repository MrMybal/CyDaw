#include <cydaw/base/FileDialog.h>
#include <cydaw/base/PathTrust.h>
#if defined(__linux__)
#include <cydaw/base/Process.h>
#include <atomic>
#include <chrono>
#include <thread>
#endif
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <shobjidl.h>
#include <windows.h>
#endif
namespace cydaw::base {
namespace {
// Picked by the user: its server may be contacted from now on.
void allowServers(const Array<File> &files) {
  for (const auto &file : files)
    if (path_trust::isRefused(file.path()))
      path_trust::allowHost(path_trust::hostOf(file.path()));
}
} // namespace
struct FileDialog::State {
#if defined(__linux__)
  std::atomic_bool alive{true};
#else
  bool alive = true;
#endif
#if defined(_WIN32)
  IFileDialog *dialog{};
#endif
};
FileDialog::FileDialog(Text title, File initial, Text filter)
    : state_(std::make_shared<State>()), title_(std::move(title)),
      filter_(std::move(filter)), initial_(std::move(initial)) {}
FileDialog::~FileDialog() { cancel(); }
void FileDialog::cancel() {
  state_->alive = false;
#if defined(_WIN32)
  if (state_->dialog)
    state_->dialog->Close(HRESULT_FROM_WIN32(ERROR_CANCELLED));
#endif
}
void FileDialog::launchAsync(int flags,
                             std::function<void(const FileDialog &)> callback) {
  cancel();
  state_ = std::make_shared<State>();
  results_.clear();
  auto state = state_;
  const auto title = title_, filter = filter_;
  const auto initial = initial_;
#if defined(__linux__)
  // Zenity uses the desktop's file chooser; the process never blocks the UI.
  std::thread([this,state,title,filter,initial,flags,callback=std::move(callback)] {
    TextList arguments{"zenity","--file-selection","--title="+title};
    if(initial!=File{})arguments.add("--filename="+initial.getFullPathName()+(initial.isDirectory()?"/":""));
    if(flags&FileDialogFlags::canSelectDirectories)arguments.add("--directory");
    else if(filter.isNotEmpty())arguments.add("--file-filter="+filter.replace(";"," "));
    if(flags&FileDialogFlags::saveMode)arguments.add("--save");
    if(flags&FileDialogFlags::warnAboutOverwriting)arguments.add("--confirm-overwrite");
    if(flags&FileDialogFlags::canSelectMultipleItems){arguments.add("--multiple");arguments.add("--separator=\n");}
    ChildProcess process;
    Array<File> results;
    if(state->alive&&process.start(arguments)) {
      std::string output;char buffer[4096];
      while(process.isRunning()) {
        if(!state->alive){process.kill();process.waitForProcessToFinish(2000);return;}
        if(auto n=process.readProcessOutput(buffer,sizeof(buffer));n>0)output.append(buffer,n);
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      while(auto n=process.readProcessOutput(buffer,sizeof(buffer)))output.append(buffer,n);
      if(process.getExitCode()==0)
        for(const auto& line:TextList::fromLines(Text::fromUTF8(output.data(),int(output.size()))))
          if(line.isNotEmpty())results.add(File(line));
    }
    EventLoop::post([this,state,results=std::move(results),callback=std::move(callback)]()mutable {
      if(!state->alive)return;
      results_=std::move(results);allowServers(results_);if(callback)callback(*this);
    });
  }).detach();
  return;
#endif
  EventLoop::post([this, state, title, filter, initial, flags,
                   callback = std::move(callback)] {
    if (!state->alive)
      return;
    Array<File> results;
#if defined(_WIN32)
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IFileDialog *dialog{};
    const bool save = (flags & FileDialogFlags::saveMode) != 0;
    if (SUCCEEDED(CoCreateInstance(
            save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr,
            CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
      state->dialog = dialog;
      FILEOPENDIALOGOPTIONS options{};
      dialog->GetOptions(&options);
      options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
      if (flags & FileDialogFlags::canSelectDirectories)
        options |= FOS_PICKFOLDERS;
      if (!save) {
        options |= FOS_FILEMUSTEXIST;
        if (flags & FileDialogFlags::canSelectMultipleItems)
          options |= FOS_ALLOWMULTISELECT;
      }
      if (save && (flags & FileDialogFlags::warnAboutOverwriting))
        options |= FOS_OVERWRITEPROMPT;
      dialog->SetOptions(options);
      dialog->SetTitle(title.toWideString().c_str());
      const auto folder =
          initial.isDirectory() ? initial : initial.getParentDirectory();
      if (folder.isDirectory()) {
        IShellItem *item{};
        if (SUCCEEDED(SHCreateItemFromParsingName(
                folder.getFullPathName().toWideString().c_str(), nullptr,
                IID_PPV_ARGS(&item)))) {
          dialog->SetFolder(item);
          item->Release();
        }
      }
      if (initial != File{} && !initial.isDirectory())
        dialog->SetFileName(initial.getFileName().toWideString().c_str());
      const auto wildcard =
          filter.isNotEmpty() ? filter.toWideString() : std::wstring(L"*.*");
      const COMDLG_FILTERSPEC filters[] = {{L"Files", wildcard.c_str()},
                                           {L"All files", L"*.*"}};
      if (!(flags & FileDialogFlags::canSelectDirectories)) {
        dialog->SetFileTypes(2, filters);
        if (save && filter.startsWith("*.")) {
          const auto ext =
              filter.substring(2).upToFirstOccurrenceOf(";", false, false);
          if (!ext.containsChar('*'))
            dialog->SetDefaultExtension(ext.toWideString().c_str());
        }
      }
      if (SUCCEEDED(dialog->Show(GetActiveWindow())) && state->alive) {
        const auto add = [&](IShellItem *item) {
          PWSTR path{};
          if (item &&
              SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            results.add(File(Text(path)));
            CoTaskMemFree(path);
          }
        };
        if (!save && (flags & FileDialogFlags::canSelectMultipleItems)) {
          IFileOpenDialog *open{};
          if (SUCCEEDED(dialog->QueryInterface(IID_PPV_ARGS(&open)))) {
            IShellItemArray *items{};
            if (SUCCEEDED(open->GetResults(&items))) {
              DWORD count{};
              items->GetCount(&count);
              for (DWORD i = 0; i < count; ++i) {
                IShellItem *item{};
                if (SUCCEEDED(items->GetItemAt(i, &item))) {
                  add(item);
                  item->Release();
                }
              }
              items->Release();
            }
            open->Release();
          }
        } else {
          IShellItem *item{};
          if (SUCCEEDED(dialog->GetResult(&item))) {
            add(item);
            item->Release();
          }
        }
      }
      state->dialog = nullptr;
      dialog->Release();
    }
    if (SUCCEEDED(initialized))
      CoUninitialize();
#endif
    if (!state->alive)
      return;
    results_ = std::move(results);
    allowServers(results_);
    if (callback)
      callback(*this);
  });
}
} // namespace cydaw::base
