// MP7RecompPortable: a small point-and-click window for the Windows release zip.
//
// It asks for the player's own Mario Party 7 disc image and an install
// folder, then runs MP7RecompPrepare.exe exactly as the README describes
// (--data "<install>\user" --game=<disc>), shows its `progress` lines in a
// progress bar, writes Play.bat, and can start the game. It installs nothing:
// no registry keys, no Program Files, no services. Everything it writes stays in
// the chosen install folder (plus an optional desktop shortcut).
//
// Build: Windows only (plain Win32 + COM, no extra dependencies).

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <atomic>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#if defined(_MSC_VER)
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

namespace fs = std::filesystem;

namespace
{
constexpr wchar_t kWindowClass[] = L"MP7RecompPortableWindow";
constexpr wchar_t kTitle[] = L"Mario Party 7 Recompiled - Portable Setup";
constexpr wchar_t kPrepareExe[] = L"MP7RecompPrepare.exe";
// The game's program: the native host (no emulator core, no JIT).
constexpr wchar_t kRunnerExe[] = L"MP7NativeHost.exe";
constexpr wchar_t kShortcutName[] = L"Mario Party 7 Recompiled.lnk";

enum ControlId : int
{
  IDC_DISC_EDIT = 101,
  IDC_DISC_BROWSE,
  IDC_INSTALL_EDIT,
  IDC_INSTALL_BROWSE,
  IDC_SHORTCUT,
  IDC_SETUP,
  IDC_PLAY,
  IDC_OPEN_FOLDER,
  IDC_PROGRESS,
  IDC_STATUS,
  IDC_LOG,
};

enum AppMessage : UINT
{
  WM_APP_PROGRESS = WM_APP + 1,  // wParam: fraction * 1000, lParam: std::wstring* status
  WM_APP_LOG,                    // lParam: std::wstring* line
  WM_APP_DONE,                   // wParam: 1 on success, lParam: std::wstring* message
};

struct Ui
{
  HWND window = nullptr;
  HWND title = nullptr;
  HWND intro = nullptr;
  HWND disc_label = nullptr;
  HWND disc_edit = nullptr;
  HWND disc_browse = nullptr;
  HWND install_label = nullptr;
  HWND install_edit = nullptr;
  HWND install_browse = nullptr;
  HWND shortcut = nullptr;
  HWND setup = nullptr;
  HWND play = nullptr;
  HWND open_folder = nullptr;
  HWND progress = nullptr;
  HWND status = nullptr;
  HWND log = nullptr;
  HFONT font = nullptr;
  HFONT title_font = nullptr;
  int dpi = 96;
};

Ui g_ui;
fs::path g_exe_dir;
std::thread g_worker;
std::atomic<bool> g_running{false};
std::atomic<bool> g_cancel{false};
HANDLE g_job = nullptr;

int Scale(int value)
{
  return MulDiv(value, g_ui.dpi, 96);
}

// ---------------------------------------------------------------------------
// Small helpers
// ---------------------------------------------------------------------------

std::wstring GetText(HWND control)
{
  const int length = GetWindowTextLengthW(control);
  std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
  GetWindowTextW(control, text.data(), length + 1);
  text.resize(static_cast<std::size_t>(length));
  return text;
}

std::wstring Trim(std::wstring text)
{
  auto not_space = [](wchar_t c) { return !std::iswspace(c) && c != L'"'; };
  text.erase(text.begin(), std::find_if(text.begin(), text.end(), not_space));
  text.erase(std::find_if(text.rbegin(), text.rend(), not_space).base(), text.end());
  return text;
}

std::wstring StripTrailingSlashes(std::wstring path)
{
  // Keep "C:\" intact.
  while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/'))
    path.pop_back();
  return path;
}

std::wstring Widen(const std::string& text)
{
  if (text.empty())
    return {};
  // MP7RecompPrepare prints ASCII, but paths can come back in UTF-8 or the ANSI
  // code page; accept either.
  UINT code_page = CP_UTF8;
  int length = MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, text.data(),
                                   static_cast<int>(text.size()), nullptr, 0);
  if (length <= 0)
  {
    code_page = CP_ACP;
    length = MultiByteToWideChar(code_page, 0, text.data(), static_cast<int>(text.size()),
                                 nullptr, 0);
  }
  std::wstring wide(static_cast<std::size_t>(std::max(length, 0)), L'\0');
  if (length > 0)
    MultiByteToWideChar(code_page, 0, text.data(), static_cast<int>(text.size()), wide.data(),
                        length);
  return wide;
}

// MP7RecompPrepare reads its arguments in the ANSI code page, so a path with
// characters outside it would arrive garbled.
bool FitsAnsiCodePage(const std::wstring& text)
{
  BOOL lossy = FALSE;
  WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, text.c_str(), -1, nullptr, 0, nullptr,
                      &lossy);
  return !lossy;
}

// Quote one argument the way the Microsoft C runtime parses it back.
std::wstring QuoteArg(const std::wstring& arg)
{
  if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos)
    return arg;
  std::wstring out = L"\"";
  for (auto it = arg.begin();; ++it)
  {
    std::size_t backslashes = 0;
    while (it != arg.end() && *it == L'\\')
    {
      ++it;
      ++backslashes;
    }
    if (it == arg.end())
    {
      out.append(backslashes * 2, L'\\');
      break;
    }
    if (*it == L'"')
    {
      out.append(backslashes * 2 + 1, L'\\');
      out.push_back(L'"');
    }
    else
    {
      out.append(backslashes, L'\\');
      out.push_back(*it);
    }
  }
  out.push_back(L'"');
  return out;
}

std::wstring BuildCommandLine(const std::vector<std::wstring>& args)
{
  std::wstring line;
  for (const auto& arg : args)
  {
    if (!line.empty())
      line.push_back(L' ');
    line += QuoteArg(arg);
  }
  return line;
}

bool SamePath(const fs::path& a, const fs::path& b)
{
  std::error_code ec;
  const std::wstring x = fs::weakly_canonical(a, ec).wstring();
  const std::wstring y = fs::weakly_canonical(b, ec).wstring();
  return CompareStringOrdinal(StripTrailingSlashes(x).c_str(), -1,
                              StripTrailingSlashes(y).c_str(), -1, TRUE) == CSTR_EQUAL;
}

fs::path ExecutableDirectory()
{
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;)
  {
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                            static_cast<DWORD>(buffer.size()));
    if (length == 0)
      return fs::current_path();
    if (length < buffer.size())
    {
      buffer.resize(length);
      break;
    }
    buffer.resize(buffer.size() * 2);
  }
  return fs::path(buffer).parent_path();
}

// True when `inner` is a folder somewhere below `outer` (not `outer` itself).
bool IsInside(const fs::path& inner, const fs::path& outer)
{
  std::error_code ec;
  const fs::path a = fs::weakly_canonical(inner, ec);
  const fs::path b = fs::weakly_canonical(outer, ec);
  auto ai = a.begin();
  for (auto bi = b.begin(); bi != b.end(); ++bi, ++ai)
  {
    if (bi->empty())
      continue;
    if (ai == a.end() ||
        CompareStringOrdinal(ai->c_str(), -1, bi->c_str(), -1, TRUE) != CSTR_EQUAL)
      return false;
  }
  return ai != a.end() && !ai->empty();
}

bool IsSetUp(const fs::path& install)
{
  std::error_code ec;
  return fs::is_regular_file(install / L"user" / L"Game" / L"sys" / L"main.dol", ec);
}

void PostString(UINT message, WPARAM wparam, std::wstring text)
{
  auto* payload = new std::wstring(std::move(text));
  if (!PostMessageW(g_ui.window, message, wparam, reinterpret_cast<LPARAM>(payload)))
    delete payload;
}

void AppendLog(const std::wstring& line)
{
  const int end = GetWindowTextLengthW(g_ui.log);
  SendMessageW(g_ui.log, EM_SETSEL, end, end);
  const std::wstring text = (end > 0 ? L"\r\n" : L"") + line;
  SendMessageW(g_ui.log, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(text.c_str()));
}

void SetStatus(const std::wstring& text)
{
  SetWindowTextW(g_ui.status, text.c_str());
}

// ---------------------------------------------------------------------------
// Pickers
// ---------------------------------------------------------------------------

std::wstring PickPath(bool folder, const std::wstring& start)
{
  std::wstring result;
  IFileOpenDialog* dialog = nullptr;
  if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&dialog))))
    return result;

  DWORD options = 0;
  dialog->GetOptions(&options);
  options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
  if (folder)
  {
    options |= FOS_PICKFOLDERS;
    dialog->SetTitle(L"Choose the install folder");
  }
  else
  {
    options |= FOS_FILEMUSTEXIST;
    static const COMDLG_FILTERSPEC filters[] = {
        {L"GameCube disc images (*.iso; *.rvz; *.gcm; *.gcz; *.wia)",
         L"*.iso;*.rvz;*.gcm;*.gcz;*.wia"},
        {L"All files (*.*)", L"*.*"},
    };
    dialog->SetFileTypes(ARRAYSIZE(filters), filters);
    dialog->SetTitle(L"Choose your Mario Party 7 disc image");
  }
  dialog->SetOptions(options);

  if (!start.empty())
  {
    std::error_code ec;
    fs::path start_dir(start);
    if (!fs::is_directory(start_dir, ec))
      start_dir = start_dir.parent_path();
    IShellItem* item = nullptr;
    if (!start_dir.empty() &&
        SUCCEEDED(SHCreateItemFromParsingName(start_dir.c_str(), nullptr, IID_PPV_ARGS(&item))))
    {
      dialog->SetFolder(item);
      item->Release();
    }
  }

  if (SUCCEEDED(dialog->Show(g_ui.window)))
  {
    IShellItem* item = nullptr;
    if (SUCCEEDED(dialog->GetResult(&item)))
    {
      PWSTR path = nullptr;
      if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
      {
        result = path;
        CoTaskMemFree(path);
      }
      item->Release();
    }
  }
  dialog->Release();
  return result;
}

// ---------------------------------------------------------------------------
// Work done on the background thread
// ---------------------------------------------------------------------------

// Copy the release's program files into another folder. The player's data
// (user\), Play.bat and default-game.txt are never copied over.
bool CopyProgramFiles(const fs::path& from, const fs::path& to, std::wstring* error)
{
  std::error_code ec;
  fs::create_directories(to, ec);
  if (ec)
  {
    *error = L"Could not create the install folder: " + Widen(ec.message());
    return false;
  }
  for (const auto& entry : fs::directory_iterator(from, ec))
  {
    const std::wstring name = entry.path().filename().wstring();
    if (CompareStringOrdinal(name.c_str(), -1, L"user", -1, TRUE) == CSTR_EQUAL ||
        CompareStringOrdinal(name.c_str(), -1, L"Play.bat", -1, TRUE) == CSTR_EQUAL ||
        CompareStringOrdinal(name.c_str(), -1, L"default-game.txt", -1, TRUE) == CSTR_EQUAL)
      continue;
    PostString(WM_APP_LOG, 0, L"Copying " + name);
    fs::copy(entry.path(), to / entry.path().filename(),
             fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
    if (ec)
    {
      *error = L"Could not copy " + name + L": " + Widen(ec.message());
      return false;
    }
  }
  if (ec)
  {
    *error = L"Could not read the program folder: " + Widen(ec.message());
    return false;
  }
  return true;
}

void HandlePrepareLine(std::string line)
{
  if (!line.empty() && line.back() == '\r')
    line.pop_back();
  if (line.empty())
    return;

  if (line.rfind("progress ", 0) == 0)
  {
    const std::string rest = line.substr(9);
    const std::size_t space = rest.find(' ');
    double fraction = 0.0;
    try
    {
      fraction = std::stod(rest.substr(0, space));
    }
    catch (...)
    {
      PostString(WM_APP_LOG, 0, Widen(line));
      return;
    }
    const std::wstring text = space == std::string::npos ? L"" : Widen(rest.substr(space + 1));
    fraction = std::clamp(fraction, 0.0, 1.0);
    PostString(WM_APP_PROGRESS, static_cast<WPARAM>(fraction * 1000.0), text);
    PostString(WM_APP_LOG, 0, text);
    return;
  }
  if (line.rfind("wrong-input game ", 0) == 0)
  {
    PostString(WM_APP_LOG, 0, L"That disc can't be used: " + Widen(line.substr(17)));
    return;
  }
  PostString(WM_APP_LOG, 0, Widen(line));
}

// Runs MP7RecompPrepare with stdout and stderr captured. Returns its exit code,
// or -1 if it could not start.
int RunPrepare(const fs::path& install, const std::wstring& disc, std::wstring* error)
{
  const fs::path prepare = install / kPrepareExe;
  std::vector<std::wstring> args = {prepare.wstring(), L"--data", (install / L"user").wstring()};
  if (!disc.empty())
    args.push_back(L"--game=" + disc);
  std::wstring command = BuildCommandLine(args);

  SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
  HANDLE read_pipe = nullptr;
  HANDLE write_pipe = nullptr;
  if (!CreatePipe(&read_pipe, &write_pipe, &inherit, 0))
  {
    *error = L"Could not create a pipe for the setup step.";
    return -1;
  }
  SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);
  HANDLE null_input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  &inherit, OPEN_EXISTING, 0, nullptr);

  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  startup.dwFlags = STARTF_USESTDHANDLES;
  startup.hStdInput = null_input;
  startup.hStdOutput = write_pipe;
  startup.hStdError = write_pipe;

  PROCESS_INFORMATION process{};
  const std::wstring work_dir = install.wstring();
  const BOOL started = CreateProcessW(prepare.c_str(), command.data(), nullptr, nullptr, TRUE,
                                      CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                                      work_dir.c_str(), &startup, &process);
  CloseHandle(write_pipe);
  if (null_input != INVALID_HANDLE_VALUE)
    CloseHandle(null_input);
  if (!started)
  {
    CloseHandle(read_pipe);
    *error = L"Could not start " + prepare.wstring() + L" (error " +
             std::to_wstring(GetLastError()) + L").";
    return -1;
  }

  // Put the setup step and everything it starts (compiler, recompiler) in a job,
  // so closing this window never leaves them running.
  if (g_job)
    AssignProcessToJobObject(g_job, process.hProcess);
  ResumeThread(process.hThread);
  CloseHandle(process.hThread);

  std::string pending;
  char buffer[4096];
  DWORD read = 0;
  while (ReadFile(read_pipe, buffer, sizeof(buffer), &read, nullptr) && read > 0)
  {
    pending.append(buffer, read);
    std::size_t newline;
    while ((newline = pending.find('\n')) != std::string::npos)
    {
      HandlePrepareLine(pending.substr(0, newline));
      pending.erase(0, newline + 1);
    }
  }
  HandlePrepareLine(pending);
  CloseHandle(read_pipe);

  WaitForSingleObject(process.hProcess, INFINITE);
  DWORD exit_code = 1;
  GetExitCodeProcess(process.hProcess, &exit_code);
  CloseHandle(process.hProcess);
  return static_cast<int>(exit_code);
}

bool WritePlayBat(const fs::path& install, std::wstring* error)
{
  std::ofstream bat(install / L"Play.bat", std::ios::binary | std::ios::trunc);
  if (!bat)
  {
    *error = L"Could not write Play.bat.";
    return false;
  }
  bat << "@echo off\r\n"
         "start \"\" \"%~dp0MP7NativeHost.exe\" --game \"%~dp0user\\Game\" --user-dir "
         "\"%~dp0user\" --window %*\r\n";
  return static_cast<bool>(bat);
}

bool CreateDesktopShortcut(const fs::path& install, std::wstring* error)
{
  PWSTR desktop = nullptr;
  if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)))
  {
    *error = L"Could not find your desktop folder.";
    return false;
  }
  const fs::path link_path = fs::path(desktop) / kShortcutName;
  CoTaskMemFree(desktop);

  const fs::path runner = install / kRunnerExe;
  const std::wstring arguments =
      BuildCommandLine({L"--game", (install / L"user" / L"Game").wstring(), L"--user-dir",
                        (install / L"user").wstring(), L"--window"});

  IShellLinkW* link = nullptr;
  if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                              IID_PPV_ARGS(&link))))
  {
    *error = L"Could not create the desktop shortcut.";
    return false;
  }
  link->SetPath(runner.c_str());
  link->SetArguments(arguments.c_str());
  link->SetWorkingDirectory(install.c_str());
  link->SetIconLocation(runner.c_str(), 0);
  link->SetDescription(L"Mario Party 7 Recompiled");
  IPersistFile* file = nullptr;
  HRESULT hr = link->QueryInterface(IID_PPV_ARGS(&file));
  if (SUCCEEDED(hr))
  {
    hr = file->Save(link_path.c_str(), TRUE);
    file->Release();
  }
  link->Release();
  if (FAILED(hr))
  {
    *error = L"Could not save the desktop shortcut.";
    return false;
  }
  return true;
}

void SetupWorker(fs::path install, std::wstring disc, bool shortcut)
{
  HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  std::wstring error;
  auto finish = [&](bool ok, std::wstring message) {
    if (SUCCEEDED(com))
      CoUninitialize();
    PostString(WM_APP_DONE, ok ? 1 : 0, std::move(message));
  };

  if (!SamePath(install, g_exe_dir))
  {
    PostString(WM_APP_PROGRESS, 0, L"Copying program files to the install folder");
    if (!CopyProgramFiles(g_exe_dir, install, &error))
      return finish(false, error);
  }

  std::error_code ec;
  if (!fs::is_regular_file(install / kPrepareExe, ec))
    return finish(false, std::wstring(kPrepareExe) + L" is missing from the install folder. "
                                                      L"Extract the whole release zip again.");

  const int code = RunPrepare(install, disc, &error);
  if (g_cancel)
    return finish(false, L"Setup was stopped.");
  if (code < 0)
    return finish(false, error);
  if (code != 0)
    return finish(false, L"Setup did not finish (exit code " + std::to_wstring(code) +
                             L"). The messages below say what went wrong.");

  if (!WritePlayBat(install, &error))
    return finish(false, error);
  if (shortcut && !CreateDesktopShortcut(install, &error))
    PostString(WM_APP_LOG, 0, error);
  if (!SamePath(install, g_exe_dir))
    PostString(WM_APP_LOG, 0,
               L"The game now lives in " + install.wstring() +
                   L". Start it from there (Play.bat) from now on.");
  finish(true, L"Mario Party 7 is ready. Press Play, or double-click Play.bat in the "
               L"install folder.");
}

// ---------------------------------------------------------------------------
// UI state
// ---------------------------------------------------------------------------

fs::path CurrentInstall()
{
  return fs::path(StripTrailingSlashes(Trim(GetText(g_ui.install_edit))));
}

void RefreshState()
{
  const bool busy = g_running;
  const std::wstring install_text = Trim(GetText(g_ui.install_edit));
  const bool set_up = !install_text.empty() && IsSetUp(CurrentInstall());
  EnableWindow(g_ui.disc_edit, !busy);
  EnableWindow(g_ui.disc_browse, !busy);
  EnableWindow(g_ui.install_edit, !busy);
  EnableWindow(g_ui.install_browse, !busy);
  EnableWindow(g_ui.shortcut, !busy);
  EnableWindow(g_ui.setup, !busy);
  EnableWindow(g_ui.play, !busy && set_up);
  EnableWindow(g_ui.open_folder, !busy && !install_text.empty());
  SetWindowTextW(g_ui.setup, set_up ? L"Set up again" : L"Set up");
}

void StartSetup()
{
  if (g_running)
    return;
  const std::wstring disc = StripTrailingSlashes(Trim(GetText(g_ui.disc_edit)));
  const std::wstring install_text = Trim(GetText(g_ui.install_edit));
  if (install_text.empty())
  {
    MessageBoxW(g_ui.window, L"Choose an install folder first.", kTitle, MB_ICONINFORMATION);
    return;
  }
  const fs::path install = CurrentInstall();
  std::error_code ec;
  if (disc.empty() && !IsSetUp(install))
  {
    MessageBoxW(g_ui.window,
                L"Choose your Mario Party 7 disc image first (.iso or .rvz).", kTitle,
                MB_ICONINFORMATION);
    return;
  }
  if (!disc.empty() && !fs::exists(fs::path(disc), ec))
  {
    MessageBoxW(g_ui.window, L"That disc image can't be found. Check the path and try again.",
                kTitle, MB_ICONWARNING);
    return;
  }
  if (IsInside(install, g_exe_dir))
  {
    MessageBoxW(g_ui.window,
                L"The install folder can't be inside the folder this program is in. Leave it "
                L"as this folder, or choose a folder somewhere else.",
                kTitle, MB_ICONWARNING);
    return;
  }
  if (!FitsAnsiCodePage(disc) || !FitsAnsiCodePage(install.wstring()))
  {
    MessageBoxW(g_ui.window,
                L"The disc image or install folder path has characters the setup step can't "
                L"read. Move it to a folder with a plain name (for example D:\\Games\\Mario "
                L"Party 7) and try again.",
                kTitle, MB_ICONWARNING);
    return;
  }

  if (g_worker.joinable())
    g_worker.join();
  SetWindowTextW(g_ui.log, L"");
  SendMessageW(g_ui.progress, PBM_SETPOS, 0, 0);
  SetStatus(disc.empty() ? L"Checking your existing setup..." : L"Starting setup...");
  AppendLog(disc.empty() ? L"No disc image chosen: refreshing the existing setup in " +
                               install.wstring()
                         : L"Setting up from " + disc + L" into " + install.wstring());
  AppendLog(L"The first setup downloads a compiler and builds the game. This can take several "
            L"minutes.");

  g_cancel = false;
  g_running = true;
  RefreshState();
  const bool shortcut = SendMessageW(g_ui.shortcut, BM_GETCHECK, 0, 0) == BST_CHECKED;
  g_worker = std::thread(SetupWorker, install, disc, shortcut);
}

void Play()
{
  const fs::path install = CurrentInstall();
  const fs::path runner = install / kRunnerExe;
  std::wstring command =
      BuildCommandLine({runner.wstring(), L"--game", (install / L"user" / L"Game").wstring(),
                        L"--user-dir", (install / L"user").wstring(), L"--window"});
  STARTUPINFOW startup{};
  startup.cb = sizeof(startup);
  PROCESS_INFORMATION process{};
  const std::wstring work_dir = install.wstring();
  if (!CreateProcessW(runner.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                      work_dir.c_str(), &startup, &process))
  {
    MessageBoxW(g_ui.window, (L"Could not start " + runner.wstring()).c_str(), kTitle,
                MB_ICONERROR);
    return;
  }
  CloseHandle(process.hThread);
  CloseHandle(process.hProcess);
  DestroyWindow(g_ui.window);
}

// ---------------------------------------------------------------------------
// Window
// ---------------------------------------------------------------------------

void Layout(int width, int height)
{
  const int margin = Scale(16);
  const int gap = Scale(8);
  const int row = Scale(24);
  const int label = Scale(20);
  const int button_w = Scale(96);
  const int inner = std::max(width - margin * 2, Scale(200));
  int y = margin;

  MoveWindow(g_ui.title, margin, y, inner, Scale(28), TRUE);
  y += Scale(32);
  MoveWindow(g_ui.intro, margin, y, inner, Scale(36), TRUE);
  y += Scale(44);

  MoveWindow(g_ui.disc_label, margin, y, inner, label, TRUE);
  y += label + Scale(2);
  MoveWindow(g_ui.disc_edit, margin, y, inner - button_w - gap, row, TRUE);
  MoveWindow(g_ui.disc_browse, margin + inner - button_w, y - 1, button_w, row + 2, TRUE);
  y += row + Scale(14);

  MoveWindow(g_ui.install_label, margin, y, inner, label, TRUE);
  y += label + Scale(2);
  MoveWindow(g_ui.install_edit, margin, y, inner - button_w - gap, row, TRUE);
  MoveWindow(g_ui.install_browse, margin + inner - button_w, y - 1, button_w, row + 2, TRUE);
  y += row + Scale(10);

  MoveWindow(g_ui.shortcut, margin, y, inner, label, TRUE);
  y += label + Scale(12);

  const int big_w = Scale(120);
  const int big_h = Scale(32);
  MoveWindow(g_ui.setup, margin, y, big_w, big_h, TRUE);
  MoveWindow(g_ui.play, margin + big_w + gap, y, big_w, big_h, TRUE);
  MoveWindow(g_ui.open_folder, margin + inner - Scale(150), y, Scale(150), big_h, TRUE);
  y += big_h + Scale(14);

  MoveWindow(g_ui.progress, margin, y, inner, Scale(18), TRUE);
  y += Scale(18) + gap;
  MoveWindow(g_ui.status, margin, y, inner, label, TRUE);
  y += label + gap;

  MoveWindow(g_ui.log, margin, y, inner, std::max(height - y - margin, Scale(60)), TRUE);
}

HWND MakeControl(const wchar_t* cls, const wchar_t* text, DWORD style, int id, DWORD ex = 0)
{
  HWND control = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10,
                                 g_ui.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                 GetModuleHandleW(nullptr), nullptr);
  SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(g_ui.font), TRUE);
  return control;
}

void CreateControls()
{
  NONCLIENTMETRICSW metrics{};
  metrics.cbSize = sizeof(metrics);
  SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0);
  g_ui.font = CreateFontIndirectW(&metrics.lfMessageFont);
  LOGFONTW title_font = metrics.lfMessageFont;
  title_font.lfHeight = MulDiv(title_font.lfHeight, 3, 2);
  title_font.lfWeight = FW_SEMIBOLD;
  g_ui.title_font = CreateFontIndirectW(&title_font);

  g_ui.title = MakeControl(L"STATIC", L"Mario Party 7 Recompiled", SS_LEFT, 0);
  SendMessageW(g_ui.title, WM_SETFONT, reinterpret_cast<WPARAM>(g_ui.title_font), TRUE);
  g_ui.intro = MakeControl(
      L"STATIC",
      L"Choose your own Mario Party 7 disc image (USA, Europe or Japan) and where to keep the game, then press "
      L"Set up. Nothing is installed on your PC: the game, saves and settings all stay in the "
      L"install folder.",
      SS_LEFT, 0);

  g_ui.disc_label = MakeControl(
      L"STATIC", L"1. Your Mario Party 7 disc image (.iso, .rvz, .gcm, .gcz, .wia)",
      SS_LEFT, 0);
  g_ui.disc_edit = MakeControl(L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, IDC_DISC_EDIT,
                               WS_EX_CLIENTEDGE);
  g_ui.disc_browse = MakeControl(L"BUTTON", L"Browse...", WS_TABSTOP | BS_PUSHBUTTON,
                                 IDC_DISC_BROWSE);

  g_ui.install_label = MakeControl(
      L"STATIC", L"2. Install folder (the game, saves and settings go in its user folder)",
      SS_LEFT, 0);
  g_ui.install_edit = MakeControl(L"EDIT", g_exe_dir.c_str(), WS_TABSTOP | ES_AUTOHSCROLL,
                                  IDC_INSTALL_EDIT, WS_EX_CLIENTEDGE);
  g_ui.install_browse = MakeControl(L"BUTTON", L"Browse...", WS_TABSTOP | BS_PUSHBUTTON,
                                    IDC_INSTALL_BROWSE);

  g_ui.shortcut = MakeControl(L"BUTTON", L"Create a desktop shortcut",
                              WS_TABSTOP | BS_AUTOCHECKBOX, IDC_SHORTCUT);

  g_ui.setup = MakeControl(L"BUTTON", L"Set up", WS_TABSTOP | BS_DEFPUSHBUTTON, IDC_SETUP);
  g_ui.play = MakeControl(L"BUTTON", L"Play", WS_TABSTOP | BS_PUSHBUTTON, IDC_PLAY);
  g_ui.open_folder = MakeControl(L"BUTTON", L"Open install folder",
                                 WS_TABSTOP | BS_PUSHBUTTON, IDC_OPEN_FOLDER);

  g_ui.progress = MakeControl(PROGRESS_CLASSW, L"", 0, IDC_PROGRESS);
  SendMessageW(g_ui.progress, PBM_SETRANGE32, 0, 1000);
  g_ui.status = MakeControl(L"STATIC", L"", SS_LEFT | SS_ENDELLIPSIS, IDC_STATUS);
  g_ui.log = MakeControl(L"EDIT", L"",
                         WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                         IDC_LOG, WS_EX_CLIENTEDGE);
  SendMessageW(g_ui.log, EM_SETLIMITTEXT, 0, 0);

  const bool set_up = IsSetUp(g_exe_dir);
  SetStatus(set_up ? L"Already set up. Press Play, or choose a disc and press Set up again."
                   : L"Not set up yet.");
  RefreshState();
}

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
  switch (message)
  {
  case WM_CREATE:
    g_ui.window = window;
    CreateControls();
    DragAcceptFiles(window, TRUE);
    return 0;

  case WM_SIZE:
    Layout(LOWORD(lparam), HIWORD(lparam));
    return 0;

  case WM_GETMINMAXINFO:
  {
    auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
    info->ptMinTrackSize.x = Scale(520);
    info->ptMinTrackSize.y = Scale(480);
    return 0;
  }

  case WM_CTLCOLORSTATIC:
  {
    HDC dc = reinterpret_cast<HDC>(wparam);
    SetBkColor(dc, GetSysColor(COLOR_WINDOW));
    SetTextColor(dc, GetSysColor(COLOR_WINDOWTEXT));
    return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_WINDOW));
  }

  case WM_DROPFILES:
  {
    HDROP drop = reinterpret_cast<HDROP>(wparam);
    wchar_t path[MAX_PATH * 4] = {};
    if (!g_running && DragQueryFileW(drop, 0, path, ARRAYSIZE(path)))
      SetWindowTextW(g_ui.disc_edit, path);
    DragFinish(drop);
    return 0;
  }

  case WM_COMMAND:
    switch (LOWORD(wparam))
    {
    case IDC_DISC_BROWSE:
    {
      const std::wstring picked = PickPath(false, Trim(GetText(g_ui.disc_edit)));
      if (!picked.empty())
        SetWindowTextW(g_ui.disc_edit, picked.c_str());
      return 0;
    }
    case IDC_INSTALL_BROWSE:
    {
      const std::wstring picked = PickPath(true, Trim(GetText(g_ui.install_edit)));
      if (!picked.empty())
        SetWindowTextW(g_ui.install_edit, picked.c_str());
      return 0;
    }
    case IDC_INSTALL_EDIT:
      if (HIWORD(wparam) == EN_CHANGE && !g_running)
      {
        RefreshState();
        SetStatus(IsSetUp(CurrentInstall()) ? L"Already set up in this folder."
                                            : L"Not set up in this folder yet.");
      }
      return 0;
    case IDC_SETUP:
    case IDOK:
      StartSetup();
      return 0;
    case IDC_PLAY:
      Play();
      return 0;
    case IDC_OPEN_FOLDER:
    {
      const fs::path install = CurrentInstall();
      std::error_code ec;
      if (fs::is_directory(install, ec))
        ShellExecuteW(window, L"open", install.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
      return 0;
    }
    }
    break;

  case WM_APP_PROGRESS:
  {
    auto* text = reinterpret_cast<std::wstring*>(lparam);
    SendMessageW(g_ui.progress, PBM_SETPOS, wparam, 0);
    if (!text->empty())
      SetStatus(*text);
    delete text;
    return 0;
  }

  case WM_APP_LOG:
  {
    auto* text = reinterpret_cast<std::wstring*>(lparam);
    AppendLog(*text);
    delete text;
    return 0;
  }

  case WM_APP_DONE:
  {
    auto* text = reinterpret_cast<std::wstring*>(lparam);
    if (g_worker.joinable())
      g_worker.join();
    g_running = false;
    if (wparam)
      SendMessageW(g_ui.progress, PBM_SETPOS, 1000, 0);
    SetStatus(*text);
    AppendLog(*text);
    if (!wparam && !g_cancel)
    {
      AppendLog(L"The compiler log is in the install folder under user\\Logs.");
      MessageBoxW(window, text->c_str(), kTitle, MB_ICONWARNING);
    }
    delete text;
    RefreshState();
    if (wparam)
      SetFocus(g_ui.play);
    return 0;
  }

  case WM_CLOSE:
    if (g_running)
    {
      if (MessageBoxW(window, L"Setup is still running. Stop it and close?", kTitle,
                      MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
        return 0;
      g_cancel = true;
      if (g_job)
        TerminateJobObject(g_job, 1);
    }
    DestroyWindow(window);
    return 0;

  case WM_DESTROY:
    if (g_worker.joinable())
    {
      if (g_job)
        TerminateJobObject(g_job, 1);
      g_worker.join();
    }
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(window, message, wparam, lparam);
}

void EnableDpiAwareness()
{
  using SetContextFn = BOOL(WINAPI*)(HANDLE);
  if (HMODULE user32 = GetModuleHandleW(L"user32.dll"))
  {
    auto set_context = reinterpret_cast<SetContextFn>(
        reinterpret_cast<void*>(GetProcAddress(user32, "SetProcessDpiAwarenessContext")));
    // DPI_AWARENESS_CONTEXT_SYSTEM_AWARE: crisp text, fonts and layout scaled together.
    if (set_context && set_context(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-2))))
      return;
  }
  SetProcessDPIAware();
}
}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR command_line, int show)
{
  // Used by the release workflow to check the program starts on a clean PC.
  if (command_line && wcsstr(command_line, L"--self-test"))
    return 0;

  g_exe_dir = ExecutableDirectory();

  // Direct launch shortcut for Playnite/Steam: skip the setup window when already set up.
  if (command_line && std::wstring_view(command_line) == L"--play" && IsSetUp(g_exe_dir))
  {
    const fs::path runner = g_exe_dir / kRunnerExe;
    std::wstring command = BuildCommandLine({runner.wstring(),
                                             L"--game",
                                             (g_exe_dir / L"user" / L"Game").wstring(),
                                             L"--user-dir",
                                             (g_exe_dir / L"user").wstring(),
                                             L"--window",
                                             L"--fullscreen",
                                             L"--skip-settings"});
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const std::wstring work_dir = g_exe_dir.wstring();
    if (!CreateProcessW(runner.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        work_dir.c_str(), &startup, &process))
      return 1;
    CloseHandle(process.hThread);
    WaitForSingleObject(process.hProcess, INFINITE);
    DWORD exit_code = 1;
    GetExitCodeProcess(process.hProcess, &exit_code);
    CloseHandle(process.hProcess);
    return static_cast<int>(exit_code);
  }

  EnableDpiAwareness();
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
  INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_PROGRESS_CLASS | ICC_STANDARD_CLASSES};
  InitCommonControlsEx(&controls);

  g_job = CreateJobObjectW(nullptr, nullptr);
  if (g_job)
  {
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
  }

  HDC screen = GetDC(nullptr);
  g_ui.dpi = GetDeviceCaps(screen, LOGPIXELSY);
  ReleaseDC(nullptr, screen);

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WindowProc;
  wc.hInstance = instance;
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
  wc.lpszClassName = kWindowClass;
  // Reuse the game's own icon when it has one.
  const fs::path runner = g_exe_dir / kRunnerExe;
  HICON large_icon = nullptr;
  HICON small_icon = nullptr;
  ExtractIconExW(runner.c_str(), 0, &large_icon, &small_icon, 1);
  wc.hIcon = large_icon ? large_icon : LoadIconW(nullptr, IDI_APPLICATION);
  wc.hIconSm = small_icon ? small_icon : LoadIconW(nullptr, IDI_APPLICATION);
  RegisterClassExW(&wc);

  RECT rect{0, 0, Scale(600), Scale(560)};
  AdjustWindowRectEx(&rect, WS_OVERLAPPEDWINDOW, FALSE, 0);
  HWND window = CreateWindowExW(0, kWindowClass, kTitle, WS_OVERLAPPEDWINDOW, CW_USEDEFAULT,
                                CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top,
                                nullptr, nullptr, instance, nullptr);
  if (!window)
    return 1;
  ShowWindow(window, show);
  UpdateWindow(window);

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0)
  {
    if (!IsDialogMessageW(window, &msg))
    {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
  }

  if (g_job)
    CloseHandle(g_job);
  CoUninitialize();
  return 0;
}
