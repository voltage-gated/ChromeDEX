#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <tlhelp32.h>
#include <wrl.h>
#include <WebView2.h>
#include <WebView2EnvironmentOptions.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

#pragma comment(lib, "Comctl32.lib")
#pragma comment(lib, "Shell32.lib")
#pragma comment(lib, "Ole32.lib")
#pragma comment(lib, "Dwmapi.lib")
#pragma comment(lib, "Ws2_32.lib")

namespace {

constexpr int kDefaultWidth = 1536;
constexpr int kDefaultHeight = 1528;
constexpr UINT_PTR kMonitorTimer = 1;
constexpr UINT_PTR kNextActionSendTimerBase = 100;
constexpr UINT kMonitorIntervalMs = 10000;
constexpr ULONGLONG kStallSuspectMs = 120000;
constexpr ULONGLONG kRecoveryReceiptTimeoutMs = 30000;
constexpr ULONGLONG kAutoRecoveryConfirmMs = 20000;
constexpr ULONGLONG kHighConfidenceAutoRecoveryConfirmMs = 5000;
constexpr int kHandoffRecommendMessages = 80;
constexpr int kHandoffStrongMessages = 130;
constexpr int kHandoffRecommendTextChars = 120000;
constexpr int kHandoffStrongTextChars = 220000;
constexpr int kHandoffAnomalyAssistMessages = 40;
constexpr int kHandoffAnomalyAssistTextChars = 60000;
constexpr int kHandoffAnomalyRecommendCount = 6;
constexpr int kHandoffAnomalyPromoteStrongCount = 8;
constexpr ULONGLONG kHandoffCanonicalizationWindowMs = 30000;
constexpr int kAppIconResource = 101;
constexpr wchar_t kAppTitle[] = L"WEB CODER v0.8.40";
constexpr wchar_t kRecoveryPrompt[] =
    L"사용자 UI에는 세션이 멈춘걸로 보인다. 중복 실행은 하지 말고 실제 session/process/artifact/tool 상태부터 확인하라; "
    L"멈췄으면 중단 지점에서만 재개하고, 진행 중이거나 완료됐으면 건드리지 말고 보고해줘. "
    L"작업 성격에 맞는 정상 도구를 우선 사용하고 한 도구에 장시간 고정하지 말라. "
    L"필요하면 AgentDock, DevSpace 1, Remote Desktop Commander 중 적합한 다른 도구로 교차확인하거나 전환하라. "
    L"동일 작업을 도구별로 중복 실행하지 말고, 한 도구가 실패/ROOT_BLOCKED/timeout이면 상태를 확인한 뒤 다른 정상 도구로 이어가라. DevSpace 2는 사용하지 말라.";
constexpr wchar_t kMachineToolRoutingRule[] =
    L"이 PC(gram)에서는 작업 성격에 맞는 정상 도구를 선택하라. 모든 턴에서 AgentDock, DevSpace 1, Remote Desktop Commander를 모두 사용할 필요는 없다. "
    L"다만 한 도구에 장시간 고정하지 말고 필요할 때 다른 도구로 교차확인하거나 전환하라. "
    L"권장 역할은 DevSpace 1=workspace 파일/코드/테스트, AgentDock=task/checkpoint/MCP 상태, Remote Desktop Commander=process/UI/OS/runtime 확인이다. "
    L"동일 작업을 여러 도구에서 중복 실행하지 말고 한 도구가 막히면 상태를 확인한 뒤 다른 정상 도구로 이어가라. DevSpace 2는 다른 컴퓨터용이므로 사용하지 말라.";

enum : int {
    ID_TAB_OVERVIEW = 10,
    ID_TAB_WORK = 11,
    ID_OVERVIEW_REFRESH = 12,
    ID_OVERVIEW_REPAIRS = 13,
    ID_REPAIR_BROWSER = 20,
    ID_REPAIR_AD = 21,
    ID_REPAIR_DS = 22,
    ID_REPAIR_DC = 23,
    ID_REPAIR_DISK = 24,
    ID_BRIDGE_INFO = 25,
    ID_PROJECT_COUNT_ONE = 26,
    ID_PROJECT_COUNT_TWO = 27,
    ID_CODEX_HELP = 28,
    ID_AUTO_RECOVERY_TOGGLE = 29,
    ID_TOOL_FOLDER_TOGGLE = 30,
};

enum ProjectControlOffset : int {
    PC_NAME = 1,
    PC_FOLDER = 2,
    PC_FOLDER_PICK = 3,
    PC_URL = 4,
    PC_NAVIGATE = 5,
    PC_MONITOR = 6,
    PC_INSPECT = 7,
    PC_SAFE_RESUME = 8,
    PC_RELOAD = 9,
    PC_NEW_CHAT = 10,
    PC_TASK = 11,
    PC_DONE = 12,
    PC_TOTAL = 13,
    PC_PROGRESS_APPLY = 14,
    PC_PROGRESS_MINUS = 15,
    PC_PROGRESS_PLUS = 16,
    PC_OPEN_FOLDER = 17,
    PC_RENAME = 18,
    PC_BRIDGE_TEST = 19,
    PC_HANDOFF = 20,
    PC_MORE = 21,
    PC_TOOL_RECOVERY = 22,
    PC_NEXT_ACTION = 23,
    PC_CODEX_CHROME = 24,
};
constexpr int ProjectBase(int index) { return 1000 + index * 100; }

HINSTANCE g_instance = nullptr;
HWND g_main = nullptr;
HWND g_overview = nullptr;
HWND g_work = nullptr;
HWND g_tabOverview = nullptr;
HWND g_tabWork = nullptr;
HWND g_projectCountLabel = nullptr;
HWND g_projectCountOneButton = nullptr;
HWND g_projectCountTwoButton = nullptr;
HWND g_autoRecoveryButton = nullptr;
HWND g_toolFolderButton = nullptr;
int g_visibleProjectCount = 2;
bool g_autoSafeRecovery = true;
bool g_toolFolderDesired = false;
bool g_toolFolderSupported = false;
bool g_toolFolderBusy = false;
bool g_toolFolderNeedsReload = false;
std::wstring g_toolFolderStatus = L"시작 대기";
std::wstring g_toolFolderExtensionId;
ComPtr<ICoreWebView2Profile7> g_toolFolderProfile;
ComPtr<ICoreWebView2BrowserExtension> g_toolFolderExtension;
HFONT g_font = nullptr;
HFONT g_fontBold = nullptr;
HBRUSH g_bgBrush = nullptr;
HBRUSH g_panelBrush = nullptr;
HBRUSH g_editBrush = nullptr;
COLORREF g_text = RGB(225, 230, 236);
COLORREF g_muted = RGB(136, 146, 158);
COLORREF g_bg = RGB(14, 17, 22);
COLORREF g_panel = RGB(19, 23, 29);
COLORREF g_edit = RGB(26, 31, 38);
COLORREF g_border = RGB(48, 55, 64);
COLORREF g_button = RGB(31, 37, 45);
COLORREF g_buttonPressed = RGB(39, 46, 56);
COLORREF g_accent = RGB(47, 129, 247);
COLORREF g_accentPressed = RGB(38, 105, 202);
COLORREF g_warning = RGB(202, 138, 4);
COLORREF g_warningPressed = RGB(161, 108, 2);
bool g_showOverview = true;
int g_healthHeartbeatTicks = 0;
std::wstring g_appDir;
std::wstring g_iniPath;
std::wstring g_browserVersion = L"초기화 중";

struct ToolRow {
    HWND name = nullptr;
    HWND status = nullptr;
    HWND action = nullptr;
};
std::array<ToolRow, 7> g_tools;

enum class BrowserState {
    Unknown,
    Ready,
    Generating,
    StalledSuspected,
    Complete,
    TurnTimeout,
    StreamError,
    LoadError,
    BrowserFailed,
    LoginRequired,
    ConversationLimit
};

struct ProjectPane {
    int index = 0;
    HWND panel = nullptr;
    HWND browserStatus = nullptr;
    HWND nameEdit = nullptr;
    HWND renameButton = nullptr;
    HWND folderEdit = nullptr;
    HWND taskEdit = nullptr;
    HWND chatOpenButton = nullptr;
    HWND safeResumeButton = nullptr;
    HWND handoffButton = nullptr;
    HWND toolRecoveryButton = nullptr;
    HWND nextActionButton = nullptr;
    HWND taskTooltip = nullptr;
    HWND bridgeButton = nullptr;
    ComPtr<ICoreWebView2Controller> controller;
    ComPtr<ICoreWebView2> webview;
    bool webviewCreating = false;
    bool monitoring = true;
    bool renaming = false;
    bool utilitiesVisible = false;
    bool inspectPending = false;
    bool recoveryPending = false;
    bool safeResumeEnterDispatched = false;
    std::wstring safeResumeTargetUrl;
    bool browserProcessFailed = false;
    bool newChatArmed = false;
    bool handoffActive = false;
    bool handoffStarterSent = false;
    bool handoffSendPending = false;
    bool handoffSendIntentRecorded = false;
    bool handoffAutoStarterAttempted = false;
    bool handoffReceiptConfirmed = false;
    bool handoffUncertain = false;
    bool incidentActive = false;
    bool recoveryStarterSent = false;
    bool recoverySendPending = false;
    bool recoverySendIntentRecorded = false;
    bool recoveryReceiptConfirmed = false;
    bool recoveryUncertain = false;
    bool recoveryVerified = false;
    bool recoveryContinueSent = false;
    bool recoveryContinueSendPending = false;
    bool recoveryContinueSendIntentRecorded = false;
    bool recoveryContinueUncertain = false;
    bool nextActionPending = false;
    bool nextActionEnterDispatched = false;
    bool nextActionSendIntentRecorded = false;
    bool nextActionUncertain = false;
    bool nextActionAwaitingSendButton = false;
    int nextActionSendButtonAttempts = 0;
    ULONGLONG recoveryStartedAt = 0;
    ULONGLONG lastAssistantChangeAt = 0;
    ULONGLONG lastObservedAt = 0;
    int recoveryBaselineUsers = -1;
    int generation = 1;
    int handoffBaselineUsers = -1;
    int handoffBaselineTurns = -1;
    int recoverySessionBaselineUsers = -1;
    int recoveryContinueBaselineUsers = -1;
    int nextActionBaselineUsers = -1;
    ULONGLONG handoffStartedAt = 0;
    ULONGLONG recoverySessionStartedAt = 0;
    ULONGLONG recoveryContinueStartedAt = 0;
    ULONGLONG nextActionStartedAt = 0;
    BrowserState state = BrowserState::Unknown;
    BrowserState previousState = BrowserState::Unknown;
    int userCount = 0;
    int assistantCount = 0;
    int conversationTextChars = 0;
    int conversationTurnCount = 0;
    bool stopVisible = false;
    bool handoffStarterMarkerVisible = false;
    bool conversationLimitReached = false;
    int sessionAnomalyCount = 0;
    int recoveryEpisodeSerial = 0;
    bool recoveryEpisodeOpen = false;
    int recoveryHealthyEvidenceCount = 0;
    int autoRecoveryEvidenceCount = 0;
    ULONGLONG autoRecoverySuspectSince = 0;
    ULONGLONG localAliasCanonicalizationArmedAt = 0;
    BrowserState autoRecoveryState = BrowserState::Unknown;
    std::wstring currentUrl;
    std::wstring linkedChatUrl;
    std::wstring lastAssistantFingerprint;
    std::wstring projectId;
    std::wstring projectName;
    std::wstring handoffId;
    std::wstring handoffSourceUrl;
    std::wstring handoffCandidateUrl;
    std::wstring handoffStatus;
    std::wstring incidentId;
    std::wstring incidentTool;
    std::wstring incidentStatus;
    std::wstring incidentSignal;
    std::wstring recoverySourceUrl;
    std::wstring recoveryChatUrl;
    std::wstring toolSignal;
    std::wstring bridgeStatus = L"ROOT 미지정";
    std::wstring lastBridgeReceipt;
    std::wstring lastRecoverySignature;
    std::wstring lastAutoRecoverySignature;
    std::wstring lastNextActionSignature;
    std::wstring pendingNextActionSignature;
    std::wstring lastNextActionKey;
    std::wstring pendingNextActionKey;
    std::wstring nextActionStatus;
    std::wstring taskTooltipText;
    std::array<wchar_t, 8192> taskTooltipBuffer{};
    bool taskTooltipVisible = false;
    std::wstring statusDetail;
};

std::array<ProjectPane, 2> g_projects;
ComPtr<ICoreWebView2Environment> g_environment;

bool CanConnectLocal(unsigned short port);
void LayoutMain();
void SetupWebView(int index);
void RefreshOverview();
void RefreshToolFolderControl();
void ApplyToolFolderSetting();
void RefreshTaskTooltipText(ProjectPane& pane);
void UpdateTaskTooltipRect(ProjectPane& pane);
void RefreshUserFacingTaskMemo(ProjectPane& pane);
const wchar_t* StateName(BrowserState state);
std::wstring NextVideoFromActionKey(const std::wstring& key);
std::wstring NextSelectionRecommendationFromActionKey(
    const std::wstring& key
);
void SendSafeResumeTrusted(
    ProjectPane& pane,
    const std::wstring& prompt,
    const std::wstring& signature
);
void MaybeAutoSafeRecovery(ProjectPane& pane);
void ClearExactRecoveryDraftOnConversationLimit(ProjectPane& pane);
void HandleConversationLimit(ProjectPane& pane);
void FinishNextActionNotSent(
    ProjectPane& pane,
    const std::wstring& reason
);

std::wstring GetText(HWND hwnd) {
    if (!hwnd) return {};
    const int len = GetWindowTextLengthW(hwnd);
    std::wstring text(static_cast<size_t>(len) + 1, L'\0');
    if (len > 0) GetWindowTextW(hwnd, text.data(), len + 1);
    text.resize(static_cast<size_t>(len));
    return text;
}

void SetFont(HWND hwnd, HFONT font = nullptr) {
    if (hwnd) SendMessageW(hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(font ? font : g_font), TRUE);
}

HWND MakeControl(
    const wchar_t* cls,
    const wchar_t* text,
    DWORD style,
    HWND parent,
    int id = 0,
    DWORD exStyle = 0
) {
    if (lstrcmpiW(cls, L"BUTTON") == 0 &&
        (style & BS_TYPEMASK) != BS_OWNERDRAW) {
        style = (style & ~BS_TYPEMASK) | BS_OWNERDRAW;
    }

    HWND hwnd = CreateWindowExW(
        exStyle, cls, text, WS_CHILD | WS_VISIBLE | style,
        0, 0, 10, 10, parent,
        id ? reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)) : nullptr,
        g_instance, nullptr
    );
    SetFont(hwnd);
    if (hwnd && lstrcmpiW(cls, L"EDIT") == 0) {
        SendMessageW(
            hwnd, EM_SETMARGINS,
            EC_LEFTMARGIN | EC_RIGHTMARGIN,
            MAKELPARAM(8, 8)
        );
    }
    return hwnd;
}

void SetBold(HWND hwnd) { SetFont(hwnd, g_fontBold); }

LRESULT CALLBACK ContainerProc(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR, DWORD_PTR
) {
    switch (msg) {
    case WM_COMMAND:
    case WM_NOTIFY:
    case WM_DRAWITEM:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN:
        return SendMessageW(g_main, msg, wParam, lParam);
    case WM_NCDESTROY:
        RemoveWindowSubclass(hwnd, ContainerProc, 1);
        break;
    default:
        break;
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void EnableContainerForwarding(HWND hwnd) {
    if (hwnd) SetWindowSubclass(hwnd, ContainerProc, 1, 0);
}

std::wstring IniRead(const wchar_t* section, const wchar_t* key, const wchar_t* fallback = L"") {
    std::array<wchar_t, 65536> buffer{};
    GetPrivateProfileStringW(section, key, fallback, buffer.data(), static_cast<DWORD>(buffer.size()), g_iniPath.c_str());
    return buffer.data();
}

void IniWrite(const wchar_t* section, const wchar_t* key, const std::wstring& value) {
    WritePrivateProfileStringW(section, key, value.c_str(), g_iniPath.c_str());
}

// Reconstructed from the documented escaped multiline INI contract.
// This is newly implemented recovery code, not claimed to be original source.
std::wstring EscapeIniMultiline(const std::wstring& text) {
    std::wstring out;
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t c = text[i];
        if (c == L'\\') out += L"\\\\";
        else if (c == L'\r') {
            if (i + 1 < text.size() && text[i + 1] == L'\n') ++i;
            out += L"\\n";
        } else if (c == L'\n') out += L"\\n";
        else out += c;
    }
    return out;
}
std::wstring UnescapeIniMultiline(const std::wstring& text) {
    std::wstring out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\\' && i + 1 < text.size()) {
            const wchar_t next = text[i + 1];
            if (next == L'n') { out += L"\r\n"; ++i; continue; }
            if (next == L'\\') { out += L'\\'; ++i; continue; }
        }
        out += text[i];
    }
    return out;
}

int ToInt(const std::wstring& text, int fallback = 0) {
    try {
        size_t consumed = 0;
        int v = std::stoi(text, &consumed);
        return consumed ? v : fallback;
    } catch (...) {
        return fallback;
    }
}

std::wstring ProjectSection(int index) {
    return L"Project" + std::to_wstring(index + 1);
}

std::wstring TrimText(std::wstring value) {
    const wchar_t* spaces = L" \t\r\n";
    const size_t first = value.find_first_not_of(spaces);
    if (first == std::wstring::npos) return {};
    const size_t last = value.find_last_not_of(spaces);
    return value.substr(first, last - first + 1);
}

std::wstring ProjectFolderValue(const ProjectPane& pane) {
    if (pane.folderEdit) {
        return TrimText(GetText(pane.folderEdit));
    }
    const std::wstring section = ProjectSection(pane.index);
    return TrimText(IniRead(section.c_str(), L"Folder", L""));
}

std::wstring ProjectTaskValue(const ProjectPane& pane) {
    if (pane.taskEdit) {
        return TrimText(GetText(pane.taskEdit));
    }
    const std::wstring section = ProjectSection(pane.index);
    return TrimText(UnescapeIniMultiline(IniRead(section.c_str(), L"Task", L"")));
}

bool IsConcreteChatUrl(const std::wstring& raw) {
    const std::wstring url = TrimText(raw);
    if (url.empty()) return false;
    if (url.rfind(L"https://chatgpt.com/", 0) != 0) return false;
    const size_t marker = url.find(L"/c/");
    if (marker == std::wstring::npos) return false;
    const size_t start = marker + 3;
    if (start >= url.size()) return false;
    const size_t end = url.find_first_of(L"?#/", start);
    const size_t length = (end == std::wstring::npos ? url.size() : end) - start;
    return length >= 8;
}

bool IsLocalChatgptConversationUrl(const std::wstring& raw) {
    std::wstring url = TrimText(raw);
    std::transform(
        url.begin(),
        url.end(),
        url.begin(),
        towlower
    );
    return
        url.find(L"/c/local-chatgpt%3a") != std::wstring::npos ||
        url.find(L"/c/local-chatgpt:") != std::wstring::npos;
}

void ArmCanonicalHandoffAlias(ProjectPane& pane) {
    pane.localAliasCanonicalizationArmedAt =
        IsLocalChatgptConversationUrl(pane.linkedChatUrl)
            ? GetTickCount64()
            : 0;
}

bool IsCanonicalHandoffAliasWindowOpen(
    const ProjectPane& pane
) {
    if (pane.localAliasCanonicalizationArmedAt == 0) {
        return false;
    }
    const ULONGLONG now = GetTickCount64();
    return
        now >= pane.localAliasCanonicalizationArmedAt &&
        now - pane.localAliasCanonicalizationArmedAt <=
            kHandoffCanonicalizationWindowMs;
}

bool TryPromoteCanonicalHandoffMain(
    ProjectPane& pane,
    const std::wstring& observedUrl,
    bool handoffMarkerVisible,
    int candidateGeneration,
    const std::wstring& candidateProject
) {
    const bool strictMarkerEvidence =
        handoffMarkerVisible &&
        candidateGeneration > 0 &&
        candidateGeneration == pane.generation &&
        TrimText(candidateProject) ==
            TrimText(pane.projectName);
    const bool recentAliasTransition =
        IsCanonicalHandoffAliasWindowOpen(pane);

    if (!strictMarkerEvidence &&
        !recentAliasTransition) {
        return false;
    }

    if (!IsLocalChatgptConversationUrl(
            pane.linkedChatUrl
        ) ||
        !IsConcreteChatUrl(observedUrl) ||
        IsLocalChatgptConversationUrl(observedUrl) ||
        observedUrl == pane.linkedChatUrl) {
        return false;
    }

    if (pane.handoffActive ||
        pane.incidentActive ||
        pane.recoveryPending ||
        pane.nextActionPending ||
        pane.nextActionUncertain ||
        pane.nextActionSendIntentRecorded) {
        return false;
    }

    pane.linkedChatUrl = observedUrl;
    pane.localAliasCanonicalizationArmedAt = 0;
    pane.statusDetail =
        L"인계 MAIN canonical URL 반영";
    return true;
}

bool TryPromoteCanonicalHandoffMainFromNavigation(
    ProjectPane& pane,
    const std::wstring& observedUrl
) {
    if (!TryPromoteCanonicalHandoffMain(
            pane,
            observedUrl,
            false,
            0,
            L""
        )) {
        return false;
    }
    pane.currentUrl = observedUrl;
    return true;
}

bool NextActionNeedsMainReturn(const ProjectPane& pane) {
    return
        pane.nextActionPending &&
        !pane.nextActionEnterDispatched &&
        !pane.handoffActive &&
        !pane.incidentActive &&
        IsConcreteChatUrl(pane.linkedChatUrl) &&
        pane.currentUrl != pane.linkedChatUrl;
}

std::wstring NextActionComposerFocusScript() {
    return LR"JS((() => {
const visible = (el) => {
  if (!el) return false;
  const s = getComputedStyle(el);
  return s.display !== 'none' &&
    s.visibility !== 'hidden' &&
    el.getClientRects().length > 0;
};

const composer = [...document.querySelectorAll(
  '#prompt-textarea,[data-testid="composer-text-input"],[contenteditable="true"][role="textbox"],.ProseMirror[contenteditable="true"],textarea'
)].find((el) => visible(el) && !el.closest('[aria-hidden="true"]'));

if (!composer) return 'NO_COMPOSER';

try {
  composer.focus({preventScroll: true});
} catch (_) {
  composer.focus();
}

const active = document.activeElement;
const ownsFocus =
  active === composer ||
  (active && composer.contains(active));

return ownsFocus
  ? 'COMPOSER_FOCUSED'
  : 'COMPOSER_FOCUS_LOST';
})())JS";
}

std::string Utf8(const std::wstring& value) {
    if (value.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

bool WriteUtf8File(const std::filesystem::path& path, const std::wstring& value) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) return false;
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) return false;
    const std::string bytes = Utf8(value);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    return stream.good();
}

std::wstring GenerateProjectId() {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) {
        return L"project-" + std::to_wstring(GetTickCount64());
    }
    wchar_t buffer[64]{};
    StringFromGUID2(guid, buffer, static_cast<int>(std::size(buffer)));
    std::wstring value(buffer);
    if (!value.empty() && value.front() == L'{') value.erase(value.begin());
    if (!value.empty() && value.back() == L'}') value.pop_back();
    std::transform(value.begin(), value.end(), value.begin(), towlower);
    return value;
}

std::filesystem::path BridgeProjectDir(const ProjectPane& pane) {
    return std::filesystem::path(g_appDir) / L"bridge" / pane.projectId;
}

std::filesystem::path HandoffProjectDir(const ProjectPane& pane) {
    return BridgeProjectDir(pane) / L"handoffs";
}

std::filesystem::path IncidentProjectDir(const ProjectPane& pane) {
    return BridgeProjectDir(pane) / L"incidents";
}

std::filesystem::path IncidentFile(const ProjectPane& pane) {
    if (pane.incidentId.empty()) return {};
    return IncidentProjectDir(pane) / (pane.incidentId + L".txt");
}

std::wstring LatestBridgeReceipt(const ProjectPane& pane) {
    const auto dir = BridgeProjectDir(pane) / L"receipts";
    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) return {};
    std::filesystem::file_time_type latestTime{};
    std::filesystem::path latestPath;
    bool found = false;
    for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec || !entry.is_regular_file()) continue;
        const auto t = entry.last_write_time(ec);
        if (ec) continue;
        if (!found || t > latestTime) {
            latestTime = t;
            latestPath = entry.path();
            found = true;
        }
    }
    return found ? latestPath.wstring() : std::wstring{};
}

std::filesystem::path CanonicalExistingDir(const std::wstring& raw) {
    std::error_code ec;
    std::filesystem::path path = std::filesystem::weakly_canonical(std::filesystem::path(raw), ec);
    if (ec || !std::filesystem::exists(path, ec) || !std::filesystem::is_directory(path, ec)) return {};
    return path;
}

std::wstring LowerPathPart(const std::filesystem::path& part) {
    std::wstring value = part.wstring();
    std::transform(value.begin(), value.end(), value.begin(), towlower);
    return value;
}

bool PathWithin(const std::filesystem::path& root, const std::filesystem::path& candidate) {
    if (root.empty() || candidate.empty()) return false;
    auto ri = root.begin();
    auto ci = candidate.begin();
    for (; ri != root.end(); ++ri, ++ci) {
        if (ci == candidate.end()) return false;
        if (LowerPathPart(*ri) != LowerPathPart(*ci)) return false;
    }
    return true;
}


std::wstring ReadUtf8TextFile(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return {};
    std::string bytes(
        (std::istreambuf_iterator<char>(stream)),
        std::istreambuf_iterator<char>()
    );
    if (bytes.empty()) return {};
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0,
        bytes.data(), static_cast<int>(bytes.size()),
        nullptr, 0
    );
    if (needed <= 0) return {};
    std::wstring text(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0,
        bytes.data(), static_cast<int>(bytes.size()),
        text.data(), needed
    );
    return text;
}

std::wstring JsonUnescapeSimple(const std::wstring& value) {
    std::wstring out;
    out.reserve(value.size());
    bool escaped = false;
    for (wchar_t ch : value) {
        if (!escaped) {
            if (ch == L'\\') {
                escaped = true;
            } else {
                out.push_back(ch);
            }
            continue;
        }
        escaped = false;
        switch (ch) {
        case L'\\': out.push_back(L'\\'); break;
        case L'"': out.push_back(L'"'); break;
        case L'n': out.push_back(L'\n'); break;
        case L'r': out.push_back(L'\r'); break;
        case L't': out.push_back(L'\t'); break;
        default: out.push_back(ch); break;
        }
    }
    if (escaped) out.push_back(L'\\');
    return out;
}

std::vector<std::wstring> DevSpaceAllowedRoots() {
    std::array<wchar_t, 32768> profileBuffer{};
    const DWORD profileLength = GetEnvironmentVariableW(L"USERPROFILE", profileBuffer.data(), static_cast<DWORD>(profileBuffer.size()));
    if (!profileLength || profileLength >= profileBuffer.size()) return {};
    const wchar_t* userProfile = profileBuffer.data();
    const auto configPath =
        std::filesystem::path(userProfile) /
        L".devspace" / L"config.json";
    const std::wstring text = ReadUtf8TextFile(configPath);
    if (text.empty()) return {};

    const size_t key = text.find(L"\"allowedRoots\"");
    if (key == std::wstring::npos) return {};
    const size_t open = text.find(L'[', key);
    const size_t close = text.find(L']', open);
    if (open == std::wstring::npos ||
        close == std::wstring::npos ||
        close <= open) {
        return {};
    }

    std::vector<std::wstring> roots;
    const std::wstring block = text.substr(open + 1, close - open - 1);
    bool inString = false;
    bool escaped = false;
    std::wstring current;
    for (wchar_t ch : block) {
        if (!inString) {
            if (ch == L'"') {
                inString = true;
                current.clear();
            }
            continue;
        }

        if (escaped) {
            current.push_back(L'\\');
            current.push_back(ch);
            escaped = false;
            continue;
        }

        if (ch == L'\\') {
            escaped = true;
            continue;
        }

        if (ch == L'"') {
            const std::wstring decoded =
                TrimText(JsonUnescapeSimple(current));
            if (!decoded.empty()) roots.push_back(decoded);
            inString = false;
            current.clear();
            continue;
        }

        current.push_back(ch);
    }
    return roots;
}

bool DevSpaceRootAllowed(const std::wstring& folder) {
    if (folder.empty()) return true;
    const auto candidate = CanonicalExistingDir(folder);
    if (candidate.empty()) return false;

    for (const auto& rawRoot : DevSpaceAllowedRoots()) {
        const auto root = CanonicalExistingDir(rawRoot);
        if (!root.empty() && PathWithin(root, candidate)) {
            return true;
        }
    }
    return false;
}

std::wstring DevSpaceDoctorState(const ProjectPane& pane) {
    if (!CanConnectLocal(7676)) return L"DOWN";
    const std::wstring folder = ProjectFolderValue(pane);
    if (!folder.empty() && !DevSpaceRootAllowed(folder)) {
        return L"ROOT_BLOCKED";
    }
    if (pane.toolSignal == L"DS_ROOT_BLOCKED" ||
        pane.toolSignal == L"DS_TIMEOUT") {
        return L"DEGRADED";
    }
    if (pane.incidentActive &&
        pane.incidentTool == L"DevSpace" &&
        !pane.recoveryVerified) {
        return L"RECOVERY";
    }
    return L"UP";
}


struct NextActionPlan {
    bool ok = false;
    std::wstring action;
    std::wstring memo;
    std::wstring source;
    std::wstring blocker;
};

std::wstring JsonStringField(
    const std::wstring& text,
    const std::wstring& key
) {
    const std::wstring marker = L"\"" + key + L"\"";
    const size_t kp = text.find(marker);
    if (kp == std::wstring::npos) return {};
    const size_t colon = text.find(L':', kp + marker.size());
    if (colon == std::wstring::npos) return {};
    const size_t quote = text.find_first_not_of(L" \t\r\n", colon + 1);
    if (quote == std::wstring::npos || text[quote] != L'"') return {};

    std::wstring raw;
    bool escaped = false;
    for (size_t i = quote + 1; i < text.size(); ++i) {
        const wchar_t ch = text[i];
        if (escaped) {
            raw.push_back(L'\\');
            raw.push_back(ch);
            escaped = false;
            continue;
        }
        if (ch == L'\\') {
            escaped = true;
            continue;
        }
        if (ch == L'"') {
            return JsonUnescapeSimple(raw);
        }
        raw.push_back(ch);
    }
    return {};
}

bool JsonArrayFieldHasItems(
    const std::wstring& text,
    const std::wstring& key
) {
    const std::wstring marker = L"\"" + key + L"\"";
    const size_t kp = text.find(marker);
    if (kp == std::wstring::npos) return false;
    const size_t open = text.find(L'[', kp + marker.size());
    if (open == std::wstring::npos) return false;
    const size_t close = text.find(L']', open + 1);
    if (close == std::wstring::npos) return false;
    const std::wstring body = TrimText(
        text.substr(open + 1, close - open - 1)
    );
    return !body.empty();
}

bool JsonArrayFieldContainsString(
    const std::wstring& text,
    const std::wstring& key,
    const std::wstring& value
) {
    if (value.empty()) return false;
    const std::wstring marker = L"\"" + key + L"\"";
    const size_t kp = text.find(marker);
    if (kp == std::wstring::npos) return false;
    const size_t open = text.find(L'[', kp + marker.size());
    if (open == std::wstring::npos) return false;
    const size_t close = text.find(L']', open + 1);
    if (close == std::wstring::npos || close <= open) return false;
    const std::wstring body = text.substr(open + 1, close - open - 1);
    const std::wstring needle = L"\"" + value + L"\"";
    return body.find(needle) != std::wstring::npos;
}



struct AgentDockTaskSnapshot {
    bool found = false;
    bool active = false;
    std::wstring id;
    std::wstring title;
    std::wstring project;
    std::wstring status;
    std::wstring phase;
    std::wstring summary;
    std::wstring currentStepTitle;
    int completedSteps = 0;
    int totalSteps = 0;
    std::filesystem::file_time_type modified{};
};

struct ProjectWorkSnapshot {
    bool hasProgress = false;
    bool inProgress = false;
    bool plannedComplete = false;
    bool analysisExists = false;
    std::wstring activeWorkId;
    std::wstring nextVideo;
    std::wstring nextAction;
    AgentDockTaskSnapshot task;
};

bool JsonBoolField(
    const std::wstring& text,
    const std::wstring& key,
    bool fallback = false
) {
    const std::wstring marker = L"\"" + key + L"\"";
    const size_t kp = text.find(marker);
    if (kp == std::wstring::npos) return fallback;
    const size_t colon = text.find(L':', kp + marker.size());
    if (colon == std::wstring::npos) return fallback;
    const size_t value = text.find_first_not_of(L" \t\r\n", colon + 1);
    if (value == std::wstring::npos) return fallback;
    if (text.compare(value, 4, L"true") == 0) return true;
    if (text.compare(value, 5, L"false") == 0) return false;
    return fallback;
}

std::wstring JsonArrayBody(
    const std::wstring& text,
    const std::wstring& key
) {
    const std::wstring marker = L"\"" + key + L"\"";
    const size_t kp = text.find(marker);
    if (kp == std::wstring::npos) return {};
    const size_t open = text.find(L'[', kp + marker.size());
    if (open == std::wstring::npos) return {};

    int depth = 0;
    bool inString = false;
    bool escaped = false;
    for (size_t i = open; i < text.size(); ++i) {
        const wchar_t ch = text[i];
        if (inString) {
            if (escaped) {
                escaped = false;
            } else if (ch == L'\\') {
                escaped = true;
            } else if (ch == L'\"') {
                inString = false;
            }
            continue;
        }
        if (ch == L'\"') {
            inString = true;
            continue;
        }
        if (ch == L'[') {
            ++depth;
        } else if (ch == L']') {
            --depth;
            if (depth == 0) {
                return text.substr(open + 1, i - open - 1);
            }
        }
    }
    return {};
}

std::wstring JsonFirstArrayString(
    const std::wstring& text,
    const std::wstring& key
) {
    const std::wstring body = JsonArrayBody(text, key);
    if (body.empty()) return {};
    const size_t quote = body.find(L'\"');
    if (quote == std::wstring::npos) return {};
    std::wstring raw;
    bool escaped = false;
    for (size_t i = quote + 1; i < body.size(); ++i) {
        const wchar_t ch = body[i];
        if (escaped) {
            raw.push_back(L'\\');
            raw.push_back(ch);
            escaped = false;
            continue;
        }
        if (ch == L'\\') {
            escaped = true;
            continue;
        }
        if (ch == L'\"') return JsonUnescapeSimple(raw);
        raw.push_back(ch);
    }
    return {};
}

std::wstring JsonLastArrayString(
    const std::wstring& text,
    const std::wstring& key
) {
    const std::wstring body = JsonArrayBody(text, key);
    if (body.empty()) return {};

    std::wstring last;
    size_t pos = 0;
    while (pos < body.size()) {
        const size_t quote = body.find(L'"', pos);
        if (quote == std::wstring::npos) break;

        std::wstring raw;
        bool escaped = false;
        bool closed = false;
        for (size_t i = quote + 1; i < body.size(); ++i) {
            const wchar_t ch = body[i];
            if (escaped) {
                raw.push_back(L'\\');
                raw.push_back(ch);
                escaped = false;
                continue;
            }
            if (ch == L'\\') {
                escaped = true;
                continue;
            }
            if (ch == L'"') {
                last = JsonUnescapeSimple(raw);
                pos = i + 1;
                closed = true;
                break;
            }
            raw.push_back(ch);
        }
        if (!closed) break;
    }
    return last;
}

std::filesystem::path AgentDockTaskDirectory() {
    std::array<wchar_t, 32768> profileBuffer{};
    const DWORD length = GetEnvironmentVariableW(
        L"USERPROFILE",
        profileBuffer.data(),
        static_cast<DWORD>(profileBuffer.size())
    );
    if (!length || length >= profileBuffer.size()) return {};
    return std::filesystem::path(profileBuffer.data()) /
        L".agentdock" / L"tasks";
}

AgentDockTaskSnapshot ParseAgentDockTaskSnapshot(
    const std::wstring& text
) {
    AgentDockTaskSnapshot result;
    if (text.empty()) return result;

    result.id = JsonStringField(text, L"id");
    result.title = JsonStringField(text, L"title");
    result.project = JsonStringField(text, L"project");
    result.status = JsonStringField(text, L"status");
    result.phase = JsonStringField(text, L"phase");
    result.summary = JsonStringField(text, L"summary");
    result.found = !result.id.empty() || !result.title.empty();
    result.active =
        result.status == L"active" ||
        result.status == L"in_progress";

    const std::wstring steps = JsonArrayBody(text, L"steps");
    size_t pos = 0;
    const std::wstring statusMarker = L"\"status\"";
    while (!steps.empty() &&
           (pos = steps.find(statusMarker, pos)) != std::wstring::npos) {
        const size_t objectStart = steps.rfind(L'{', pos);
        const size_t objectEnd = steps.find(L'}', pos);
        std::wstring objectText;
        if (objectStart != std::wstring::npos &&
            objectEnd != std::wstring::npos &&
            objectEnd > objectStart) {
            objectText = steps.substr(
                objectStart,
                objectEnd - objectStart + 1
            );
        }
        const std::wstring stepStatus =
            objectText.empty()
                ? JsonStringField(steps.substr(pos), L"status")
                : JsonStringField(objectText, L"status");
        if (!stepStatus.empty()) {
            ++result.totalSteps;
            if (stepStatus == L"completed") {
                ++result.completedSteps;
            } else if (
                result.currentStepTitle.empty() &&
                (stepStatus == L"in_progress" ||
                 stepStatus == L"active")
            ) {
                result.currentStepTitle =
                    JsonStringField(objectText, L"title");
            }
        }
        pos += statusMarker.size();
    }
    return result;
}

AgentDockTaskSnapshot FindLatestAgentDockTask(
    const std::wstring& workKey,
    const std::filesystem::path& taskDir = {},
    const std::wstring& ignoredTaskId = {}
) {
    AgentDockTaskSnapshot best;
    if (workKey.empty()) return best;

    const auto root =
        taskDir.empty() ? AgentDockTaskDirectory() : taskDir;
    std::error_code ec;
    if (root.empty() ||
        !std::filesystem::exists(root, ec) ||
        ec) {
        return best;
    }

    for (const auto& entry :
         std::filesystem::directory_iterator(root, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec) ||
            entry.path().extension() != L".json") {
            continue;
        }

        const std::wstring text =
            ReadUtf8TextFile(entry.path());
        if (text.empty()) {
            continue;
        }

        AgentDockTaskSnapshot candidate =
            ParseAgentDockTaskSnapshot(text);
        if (!candidate.found ||
            (!ignoredTaskId.empty() &&
             candidate.id == ignoredTaskId) ||
            candidate.title.find(workKey) ==
                std::wstring::npos) {
            continue;
        }

        candidate.modified =
            std::filesystem::last_write_time(
                entry.path(),
                ec
            );
        if (ec) {
            ec.clear();
            continue;
        }

        const bool prefer =
            !best.found ||
            (candidate.active && !best.active) ||
            (candidate.active == best.active &&
             candidate.modified > best.modified);
        if (prefer) best = candidate;
    }
    return best;
}

AgentDockTaskSnapshot FindRecentActiveProjectTask(
    const ProjectPane& pane
) {
    AgentDockTaskSnapshot best;
    std::wstring key = TrimText(pane.projectName);
    if (key.empty()) return best;
    std::transform(
        key.begin(),
        key.end(),
        key.begin(),
        towlower
    );

    const auto root = AgentDockTaskDirectory();
    std::error_code ec;
    if (root.empty() ||
        !std::filesystem::exists(root, ec) ||
        ec) {
        return best;
    }
    const auto now =
        std::filesystem::file_time_type::clock::now();

    for (const auto& entry :
         std::filesystem::directory_iterator(root, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec) ||
            entry.path().extension() != L".json") {
            continue;
        }

        const std::wstring text =
            ReadUtf8TextFile(entry.path());
        if (text.empty()) continue;

        AgentDockTaskSnapshot candidate =
            ParseAgentDockTaskSnapshot(text);
        if (!candidate.found || !candidate.active) {
            continue;
        }

        std::wstring title = candidate.title;
        std::wstring project = candidate.project;
        std::transform(
            title.begin(),
            title.end(),
            title.begin(),
            towlower
        );
        std::transform(
            project.begin(),
            project.end(),
            project.begin(),
            towlower
        );

        const bool projectMatch =
            (!project.empty() &&
             (project.find(key) != std::wstring::npos ||
              key.find(project) != std::wstring::npos));
        const bool titleMatch =
            title.find(key) != std::wstring::npos;
        if (!projectMatch && !titleMatch) {
            continue;
        }

        candidate.modified =
            std::filesystem::last_write_time(
                entry.path(),
                ec
            );
        if (ec) {
            ec.clear();
            continue;
        }
        if (candidate.modified <= now &&
            now - candidate.modified >
                std::chrono::hours(24)) {
            continue;
        }
        if (!best.found ||
            candidate.modified > best.modified) {
            best = candidate;
        }
    }
    return best;
}

bool HasActiveBackendEvidence(
    const ProjectPane& pane,
    const ProjectWorkSnapshot& work
) {
    if (work.inProgress ||
        (work.task.found && work.task.active)) {
        return true;
    }
    return FindRecentActiveProjectTask(pane).active;
}

ProjectWorkSnapshot ReadProjectWorkSnapshot(
    const ProjectPane& pane
) {
    ProjectWorkSnapshot result;
    const auto root = CanonicalExistingDir(
        ProjectFolderValue(pane)
    );
    if (root.empty()) return result;

    const auto progressPath =
        root / L"reports" / L"analysis_progress.json";
    if (!std::filesystem::exists(progressPath)) {
        return result;
    }

    const std::wstring progress =
        ReadUtf8TextFile(progressPath);
    if (progress.empty()) return result;

    result.hasProgress = true;
    result.nextVideo = TrimText(
        JsonStringField(progress, L"next_video")
    );
    result.inProgress = JsonArrayFieldHasItems(
        progress,
        L"analysis_in_progress"
    );
    result.plannedComplete = JsonBoolField(
        progress,
        L"planned_batches_complete",
        false
    );
    result.nextAction = TrimText(
        JsonStringField(progress, L"next_action")
    );
    const std::wstring staleAgentDockTaskId =
        TrimText(JsonStringField(
            progress,
            L"stale_agentdock_task_card"
        ));

    const std::wstring progressWorkId =
        TrimText(JsonFirstArrayString(
            progress,
            L"analysis_in_progress"
        ));
    const std::wstring lastActionKey =
        !pane.pendingNextActionKey.empty()
            ? pane.pendingNextActionKey
            : pane.lastNextActionKey;
    const std::wstring lastActionVideo =
        NextVideoFromActionKey(lastActionKey);
    const std::wstring lastActionRecommendation =
        NextSelectionRecommendationFromActionKey(
            lastActionKey
        );
    const std::wstring progressRecommendation =
        TrimText(JsonStringField(
            progress,
            L"recommended_next_task"
        ));

    // Highest priority: explicit checkpoint in-progress work.
    if (!progressWorkId.empty()) {
        result.activeWorkId = progressWorkId;
        result.task =
            FindLatestAgentDockTask(
                progressWorkId,
                {},
                staleAgentDockTaskId
            );
    }

    // Important overlap case: the cumulative checkpoint may already
    // advance next_video while the just-finished authoritative task
    // is still active in update/closeout. Do not lose that active task.
    if (result.activeWorkId.empty() &&
        !lastActionVideo.empty()) {
        const AgentDockTaskSnapshot priorTask =
            FindLatestAgentDockTask(
                lastActionVideo,
                {},
                staleAgentDockTaskId
            );
        if (priorTask.found && priorTask.active) {
            result.activeWorkId = lastActionVideo;
            result.task = priorTask;
        }
    }

    if (result.activeWorkId.empty() &&
        !lastActionRecommendation.empty()) {
        const AgentDockTaskSnapshot recommendedTask =
            FindLatestAgentDockTask(
                lastActionRecommendation,
                {},
                staleAgentDockTaskId
            );
        if (recommendedTask.found &&
            recommendedTask.active) {
            result.activeWorkId =
                lastActionRecommendation;
            result.task = recommendedTask;
        }
    }

    // Otherwise describe the newly prepared next work, or the latest
    // completed work in terminal planned-batch state.
    if (!result.task.found) {
        std::wstring workKey = result.nextVideo;
        if (workKey.empty() &&
            !progressRecommendation.empty()) {
            workKey = progressRecommendation;
        }
        if (workKey.empty() && result.plannedComplete) {
            workKey = TrimText(
                JsonLastArrayString(
                    progress,
                    L"analyzed_new_complete"
                )
            );
        }
        if (workKey.empty()) {
            workKey = !lastActionRecommendation.empty()
                ? lastActionRecommendation
                : lastActionVideo;
        }
        result.task = FindLatestAgentDockTask(
            workKey,
            {},
            staleAgentDockTaskId
        );
        if (result.task.found && result.task.active) {
            result.activeWorkId = workKey;
        }
    }

    if (!result.nextVideo.empty()) {
        result.analysisExists =
            std::filesystem::exists(
                root / L"reports" /
                (L"analysis_" +
                 result.nextVideo +
                 L".json")
            );
    }

    return result;
}

std::wstring HumanChatStatus(
    const ProjectPane& pane,
    bool workActive
) {
    switch (pane.state) {
    case BrowserState::Generating:
        return L"Chat 응답 생성 중";
    case BrowserState::StalledSuspected:
        return workActive
            ? L"Chat 응답 지연 의심"
            : L"Chat 멈춤 의심";
    case BrowserState::StreamError:
        return L"Chat 응답 오류";
    case BrowserState::TurnTimeout:
        return L"Chat 응답 시간 초과";
    case BrowserState::LoadError:
    case BrowserState::BrowserFailed:
        return L"Chat 로드 오류";
    case BrowserState::LoginRequired:
        return L"Chat 로그인 필요";
    case BrowserState::ConversationLimit:
        return L"Chat 대화 한도 도달";
    case BrowserState::Ready:
    case BrowserState::Complete:
        return workActive ? L"" : L"Chat 정상";
    default:
        return L"Chat 상태 확인 중";
    }
}


enum class HandoffRecommendation {
    None,
    Recommend,
    Strong
};

HandoffRecommendation GetHandoffRecommendation(
    const ProjectPane& pane
) {
    if (pane.state == BrowserState::ConversationLimit) {
        return HandoffRecommendation::Strong;
    }
    const int totalMessages = std::max(
        std::max(0, pane.userCount) +
        std::max(0, pane.assistantCount),
        std::max(0, pane.conversationTurnCount)
    );
    const bool strongByLength =
        totalMessages >= kHandoffStrongMessages ||
        pane.conversationTextChars >= kHandoffStrongTextChars;
    if (strongByLength) {
        return HandoffRecommendation::Strong;
    }

    const bool recommendByLength =
        totalMessages >= kHandoffRecommendMessages ||
        pane.conversationTextChars >= kHandoffRecommendTextChars;
    if (recommendByLength) {
        return
            pane.sessionAnomalyCount >=
                kHandoffAnomalyPromoteStrongCount
                ? HandoffRecommendation::Strong
                : HandoffRecommendation::Recommend;
    }

    const bool matureEnoughForAnomaly =
        totalMessages >= kHandoffAnomalyAssistMessages ||
        pane.conversationTextChars >=
            kHandoffAnomalyAssistTextChars;
    if (matureEnoughForAnomaly &&
        pane.sessionAnomalyCount >=
            kHandoffAnomalyRecommendCount) {
        return HandoffRecommendation::Recommend;
    }

    return HandoffRecommendation::None;
}

std::wstring HandoffRecommendationLabel(
    const ProjectPane& pane,
    bool workActive
) {
    if (pane.state == BrowserState::ConversationLimit) {
        return L"세션 인계 필요";
    }
    const auto level = GetHandoffRecommendation(pane);
    if (level == HandoffRecommendation::None) return {};
    if (workActive) {
        return level == HandoffRecommendation::Strong
            ? L"현재 작업 종료 후 세션 인계 강력 권장"
            : L"현재 작업 종료 후 세션 인계 권장";
    }
    return level == HandoffRecommendation::Strong
        ? L"세션 인계 강력 권장"
        : L"세션 인계 권장";
}

std::wstring SessionLengthDetail(
    const ProjectPane& pane
) {
    const int totalMessages = std::max(
        std::max(0, pane.userCount) +
        std::max(0, pane.assistantCount),
        std::max(0, pane.conversationTurnCount)
    );
    std::wstring line = L"세션: ";
    if (totalMessages > 0) {
        line +=
            L"메시지 " +
            std::to_wstring(totalMessages) + L"개";
    } else {
        line += L"메시지 수 미확인";
    }
    line +=
        L" · 대화 텍스트 약 " +
        std::to_wstring(
            std::max(0, pane.conversationTextChars) / 1000
        ) +
        L"k자 · 이상 신호 " +
        std::to_wstring(
            std::max(0, pane.sessionAnomalyCount)
        ) +
        L"회";
    const std::wstring handoff =
        HandoffRecommendationLabel(pane, false);
    if (!handoff.empty()) {
        line += L" · " + handoff;
    }
    return line;
}

bool IsAutoRecoverableState(BrowserState state) {
    return
        state == BrowserState::StalledSuspected ||
        state == BrowserState::StreamError ||
        state == BrowserState::TurnTimeout;
}

bool IsHighConfidenceDeadTurn(const ProjectPane& pane) {
    return
        pane.state == BrowserState::StreamError &&
        !pane.stopVisible;
}

bool IsSessionAnomalyState(BrowserState state) {
    return
        IsAutoRecoverableState(state) ||
        state == BrowserState::LoadError ||
        state == BrowserState::BrowserFailed ||
        state == BrowserState::ConversationLimit;
}


enum class AutoRecoveryEvidenceState {
    Clear,
    ActiveBackend,
    CheckpointInProgress,
    UncertainTransaction
};

bool AutoRecoveryEvidenceBlocks(
    AutoRecoveryEvidenceState evidence,
    bool highConfidenceDeadTurn
) {
    if (evidence ==
        AutoRecoveryEvidenceState::UncertainTransaction) {
        return true;
    }
    if (evidence == AutoRecoveryEvidenceState::ActiveBackend ||
        evidence == AutoRecoveryEvidenceState::CheckpointInProgress) {
        return !highConfidenceDeadTurn;
    }
    return false;
}

AutoRecoveryEvidenceState EvaluateAutoRecoveryEvidence(
    const ProjectPane& pane,
    const ProjectWorkSnapshot& work
) {
    if (pane.handoffActive ||
        pane.handoffUncertain ||
        pane.incidentActive ||
        pane.recoveryPending ||
        pane.recoveryUncertain ||
        pane.recoveryContinueUncertain ||
        pane.nextActionPending ||
        pane.nextActionUncertain ||
        pane.nextActionSendIntentRecorded) {
        return AutoRecoveryEvidenceState::UncertainTransaction;
    }
    if (work.task.found && work.task.active) {
        return AutoRecoveryEvidenceState::ActiveBackend;
    }
    if (work.inProgress) {
        return AutoRecoveryEvidenceState::CheckpointInProgress;
    }
    return AutoRecoveryEvidenceState::Clear;
}

std::wstring BuildTechnicalStatusLine(
    const ProjectPane& pane
) {
    const std::wstring bridgeLabel =
        pane.bridgeStatus == L"ROOT 미지정" ? L"없음" :
        pane.bridgeStatus == L"ROOT 오류" ? L"오류" :
        pane.bridgeStatus;

    std::wstring line =
        L"진단: G" +
        std::to_wstring(std::max(1, pane.generation)) +
        L" · GPT " + std::wstring(StateName(pane.state)) +
        L" · CHAT " +
        (pane.linkedChatUrl.empty()
            ? std::wstring(L"없음")
            : std::wstring(L"연결")) +
        L" · BRIDGE " + bridgeLabel;

    const std::wstring dsState =
        DevSpaceDoctorState(pane);
    if (dsState != L"UP") {
        line += L" · DS " + dsState;
    }

    if (pane.handoffActive) {
        line += L" · HANDOFF";
        if (pane.handoffUncertain) {
            line += L" UNKNOWN_NO_REPLAY";
        }
    } else if (pane.incidentActive) {
        line += L" · RECOVERY";
        if (pane.recoveryUncertain ||
            pane.recoveryContinueUncertain) {
            line += L" UNKNOWN_NO_REPLAY";
        }
    } else if (pane.recoveryPending) {
        line += L" · SAFE_RESUME 확인 중";
    } else if (
        pane.nextActionUncertain ||
        pane.nextActionSendIntentRecorded
    ) {
        line += L" · NEXT UNKNOWN_NO_REPLAY";
    }

    if (!pane.statusDetail.empty()) {
        line += L" · " + pane.statusDetail;
    }
    return line;
}

std::wstring AppendHandoffRecommendation(
    const ProjectPane& pane,
    bool workActive,
    std::wstring summary
) {
    const std::wstring recommendation =
        HandoffRecommendationLabel(pane, workActive);
    if (!recommendation.empty() &&
        summary.find(recommendation) ==
            std::wstring::npos) {
        summary += L" · " + recommendation;
    }
    return summary;
}

std::wstring StripStoredHandoffRecommendationSuffixes(
    std::wstring summary
) {
    const std::array<std::wstring, 4> labels{
        L"세션 인계 권장",
        L"세션 인계 강력 권장",
        L"현재 작업 종료 후 세션 인계 권장",
        L"현재 작업 종료 후 세션 인계 강력 권장"
    };

    bool removed = true;
    while (removed && !summary.empty()) {
        removed = false;
        for (const auto& label : labels) {
            if (summary == label) {
                summary.clear();
                removed = true;
                break;
            }
            const std::wstring suffix =
                L" · " + label;
            if (summary.size() >= suffix.size() &&
                summary.compare(
                    summary.size() - suffix.size(),
                    suffix.size(),
                    suffix
                ) == 0) {
                summary.erase(
                    summary.size() - suffix.size()
                );
                summary = TrimText(summary);
                removed = true;
                break;
            }
        }
    }
    return TrimText(summary);
}

std::wstring BuildUserFacingSummary(
    const ProjectPane& pane,
    const ProjectWorkSnapshot& work
) {
    const bool taskActive =
        work.task.found && work.task.active;

    const auto appendAbnormalChat =
        [&](std::wstring summary) {
            if (pane.state == BrowserState::StreamError ||
                pane.state == BrowserState::StalledSuspected ||
                pane.state == BrowserState::TurnTimeout ||
                pane.state == BrowserState::LoadError ||
                pane.state == BrowserState::BrowserFailed) {
                const std::wstring chat =
                    HumanChatStatus(pane, false);
                if (!chat.empty()) {
                    summary += L" · " + chat;
                }
            }
            return summary;
        };

    if (pane.handoffActive) {
        return pane.handoffUncertain
            ? L"세션 인계 결과 확인 필요 · 자동 재전송 안 함"
            : L"세션 인계 진행 중 · 기존 MAIN 보존";
    }
    if (pane.incidentActive) {
        return (pane.recoveryUncertain ||
                pane.recoveryContinueUncertain)
            ? L"도구 복구 결과 확인 필요 · 자동 재전송 안 함"
            : L"도구 복구 진행 중 · 원래 작업은 재실행 안 함";
    }
    if (pane.nextActionUncertain ||
        pane.nextActionSendIntentRecorded) {
        return L"이전 작업 전송 결과 확인 필요 · 자동 재실행 안 함";
    }

    if (pane.state == BrowserState::ConversationLimit) {
        std::wstring summary =
            L"Chat 대화 한도 도달 · 세션 인계 필요";
        if (taskActive && work.task.totalSteps > 0) {
            summary +=
                L" · 현재 작업 " +
                std::to_wstring(work.task.completedSteps) +
                L"/" +
                std::to_wstring(work.task.totalSteps) +
                L" 상태 보존";
        }
        return summary;
    }

    if (taskActive) {
        const bool closing =
            work.task.totalSteps > 0 &&
            work.task.completedSteps >= work.task.totalSteps - 1;
        std::wstring summary =
            closing ? L"작업 마무리 중" : L"작업 진행 중";
        if (work.task.totalSteps > 0) {
            summary +=
                L" " +
                std::to_wstring(work.task.completedSteps) +
                L"/" +
                std::to_wstring(work.task.totalSteps);
        }
        const std::wstring currentWork =
            !work.activeWorkId.empty()
                ? work.activeWorkId
                : work.nextVideo;
        if (!currentWork.empty()) {
            summary += L" · " + currentWork;
        }
        if (!work.nextVideo.empty() &&
            work.nextVideo != currentWork) {
            summary +=
                L" · 다음 " + work.nextVideo + L" 준비됨";
        }
        const std::wstring chat =
            HumanChatStatus(pane, true);
        if (!chat.empty()) {
            summary += L" · " + chat;
        }
        return AppendHandoffRecommendation(
            pane, true, summary
        );
    }

    if (work.inProgress) {
        std::wstring summary =
            L"작업 진행 중으로 기록됨";
        if (!work.nextVideo.empty()) {
            summary += L" · " + work.nextVideo;
        }
        summary += L" · 실제 실행 상태 확인 필요";
        return AppendHandoffRecommendation(
            pane, true, appendAbnormalChat(summary)
        );
    }

    if (work.analysisExists &&
        !work.nextVideo.empty()) {
        return AppendHandoffRecommendation(
            pane,
            false,
            appendAbnormalChat(
                L"분석 결과 생성됨 · " +
                work.nextVideo +
                L" · 누적 기록 확인 필요"
            )
        );
    }

    if (!work.nextVideo.empty()) {
        return AppendHandoffRecommendation(
            pane,
            false,
            appendAbnormalChat(
                L"다음 작업 준비됨 · " +
                work.nextVideo +
                L" · 아직 시작 안 함"
            )
        );
    }

    if (work.plannedComplete) {
        return AppendHandoffRecommendation(
            pane,
            false,
            appendAbnormalChat(
                L"계획된 분석 완료 · 다음 검토 항목 선택 필요"
            )
        );
    }

    const std::wstring chat =
        HumanChatStatus(pane, false);
    if (pane.state == BrowserState::StreamError ||
        pane.state == BrowserState::StalledSuspected ||
        pane.state == BrowserState::TurnTimeout ||
        pane.state == BrowserState::LoadError ||
        pane.state == BrowserState::BrowserFailed) {
        return AppendHandoffRecommendation(
            pane,
            false,
            chat +
            L" · 실제 작업 상태 확인 필요"
        );
    }

    const std::wstring existing =
        TrimText(ProjectTaskValue(pane));
    if (!existing.empty()) {
        const size_t end = existing.find_first_of(
            L"\r\n"
        );
        std::wstring first =
            end == std::wstring::npos
                ? existing
                : existing.substr(0, end);
        const std::wstring prefix = L"현재 상황:";
        if (first.rfind(prefix, 0) == 0) {
            first = TrimText(
                first.substr(prefix.size())
            );
        }
        first =
            StripStoredHandoffRecommendationSuffixes(
                first
            );
        const bool healthyChat =
            pane.state == BrowserState::Ready ||
            pane.state == BrowserState::Complete;
        if (healthyChat &&
            first.rfind(L"Chat ", 0) == 0) {
            first.clear();
        }
        if (!first.empty()) {
            return AppendHandoffRecommendation(
                pane, false, first
            );
        }
    }
    return AppendHandoffRecommendation(
        pane, false, L"다음 작업 대기"
    );
}

std::wstring NextVideoFromActionKey(const std::wstring& key) {
    static const std::wstring prefix = L"authoritative next_video ";
    if (key.rfind(prefix, 0) != 0) return {};
    return TrimText(key.substr(prefix.size()));
}

std::wstring NextSelectionAnchorFromActionKey(
    const std::wstring& key
) {
    static const std::wstring prefix =
        L"authoritative select_next_after ";
    if (key.rfind(prefix, 0) != 0) return {};
    const std::wstring payload =
        TrimText(key.substr(prefix.size()));
    static const std::wstring marker =
        L" | recommended ";
    const size_t markerPos = payload.find(marker);
    return TrimText(
        markerPos == std::wstring::npos
            ? payload
            : payload.substr(0, markerPos)
    );
}

std::wstring NextSelectionRecommendationFromActionKey(
    const std::wstring& key
) {
    static const std::wstring prefix =
        L"authoritative select_next_after ";
    if (key.rfind(prefix, 0) != 0) return {};
    const std::wstring payload =
        TrimText(key.substr(prefix.size()));
    static const std::wstring marker =
        L" | recommended ";
    const size_t markerPos = payload.find(marker);
    if (markerPos == std::wstring::npos) return {};
    return TrimText(payload.substr(markerPos + marker.size()));
}

std::wstring AwaitAuthoritativeAnchor(
    const std::wstring& nextAction
) {
    static const std::wstring prefix =
        L"await_authoritative_next_after_";
    if (nextAction.rfind(prefix, 0) != 0) return {};
    return TrimText(nextAction.substr(prefix.size()));
}

std::wstring NormalizeAuthoritativeFrom(
    const std::wstring& raw
) {
    const std::wstring value = TrimText(raw);
    static const std::wstring underscorePrefix =
        L"select_next_after_";
    if (value.rfind(underscorePrefix, 0) == 0) {
        return TrimText(value.substr(underscorePrefix.size()));
    }

    static const std::wstring spacedPrefix =
        L"authoritative select_next_after ";
    if (value.rfind(spacedPrefix, 0) == 0) {
        return TrimText(value.substr(spacedPrefix.size()));
    }
    return value;
}

bool FindCompletedArtifactPredecessor(
    const std::filesystem::path& reports,
    const std::wstring& taskId,
    const std::wstring& selectionAction,
    std::wstring& predecessor,
    bool& exactSelectionCheckpoint
) {
    predecessor.clear();
    exactSelectionCheckpoint = false;

    std::error_code ec;
    for (std::filesystem::directory_iterator it(reports, ec), end;
         !ec && it != end;
         it.increment(ec)) {
        if (ec || !it->is_regular_file(ec)) {
            continue;
        }
        const auto path = it->path();
        const std::wstring filename = path.filename().wstring();
        if (path.extension() != L".json" ||
            filename.rfind(L"analysis_", 0) != 0) {
            continue;
        }

        const std::wstring artifact = ReadUtf8TextFile(path);
        if (artifact.empty()) {
            continue;
        }

        const std::wstring artifactTask =
            TrimText(JsonStringField(artifact, L"task_id"));
        if (artifactTask != taskId) {
            continue;
        }

        const std::wstring status =
            TrimText(JsonStringField(artifact, L"status"));
        if (status.rfind(L"completed", 0) != 0) {
            continue;
        }

        const std::wstring checkpoint =
            TrimText(JsonStringField(
                artifact,
                L"selection_checkpoint"
            ));
        exactSelectionCheckpoint =
            !selectionAction.empty() &&
            checkpoint == selectionAction;

        predecessor = NormalizeAuthoritativeFrom(
            JsonStringField(
                artifact,
                L"authoritative_from"
            )
        );
        return true;
    }
    return false;
}

bool HasExactCompletedSelectionEvidence(
    const std::filesystem::path& root,
    const std::wstring& selectionAction,
    const std::wstring& currentAnchor,
    const std::wstring& progress
) {
    const std::wstring selectionAnchor =
        NextSelectionAnchorFromActionKey(selectionAction);
    if (selectionAnchor.empty() ||
        currentAnchor.empty() ||
        selectionAnchor != currentAnchor) {
        return false;
    }

    if (JsonArrayFieldHasItems(
            progress,
            L"analysis_in_progress"
        ) ||
        !JsonBoolField(
            progress,
            L"planned_batches_complete",
            false
        )) {
        return false;
    }

    const std::wstring progressAnchor =
        AwaitAuthoritativeAnchor(
            TrimText(JsonStringField(
                progress,
                L"next_action"
            ))
        );
    if (progressAnchor != currentAnchor) {
        return false;
    }

    const std::wstring lastTask =
        TrimText(JsonStringField(
            progress,
            L"last_authoritative_nonvideo_task"
        ));
    const std::wstring lastStatus =
        TrimText(JsonStringField(
            progress,
            L"last_authoritative_nonvideo_status"
        ));
    const std::wstring lastArtifact =
        TrimText(JsonStringField(
            progress,
            L"last_authoritative_nonvideo_artifact"
        ));
    const std::wstring expectedArtifact =
        L"analysis_" + currentAnchor + L".json";

    if (lastTask != currentAnchor ||
        lastStatus.rfind(L"completed", 0) != 0) {
        return false;
    }

    if (lastArtifact == expectedArtifact) {
        const auto artifactPath =
            root / L"reports" / expectedArtifact;
        if (!std::filesystem::exists(artifactPath)) {
            return false;
        }

        const std::wstring artifact =
            ReadUtf8TextFile(artifactPath);
        if (artifact.empty()) {
            return false;
        }

        const std::wstring artifactTask =
            TrimText(JsonStringField(
                artifact,
                L"task_id"
            ));
        const std::wstring artifactStatus =
            TrimText(JsonStringField(
                artifact,
                L"status"
            ));
        return artifactTask == currentAnchor &&
               artifactStatus == lastStatus &&
               artifactStatus.rfind(L"completed", 0) == 0;
    }

    const std::wstring nextRecommendation =
        TrimText(JsonStringField(
            progress,
            L"recommended_next_task"
        ));
    if (lastArtifact.empty() ||
        nextRecommendation.empty() ||
        nextRecommendation == currentAnchor) {
        return false;
    }

    const std::filesystem::path declaredName(lastArtifact);
    if (declaredName.has_parent_path() ||
        declaredName.filename().wstring() != lastArtifact ||
        declaredName.extension() != L".json") {
        return false;
    }

    const auto declaredPath =
        root / L"reports" / declaredName;
    std::error_code declaredEc;
    if (!std::filesystem::is_regular_file(
            declaredPath,
            declaredEc
        )) {
        return false;
    }

    const std::wstring declaredArtifact =
        ReadUtf8TextFile(declaredPath);
    if (declaredArtifact.empty()) {
        return false;
    }

    const std::wstring declaredTask =
        TrimText(JsonStringField(
            declaredArtifact,
            L"task_id"
        ));
    const std::wstring declaredStatus =
        TrimText(JsonStringField(
            declaredArtifact,
            L"status"
        ));

    if (!declaredTask.empty() &&
        declaredTask != currentAnchor) {
        return false;
    }
    if (!declaredStatus.empty() &&
        (declaredStatus != lastStatus ||
         declaredStatus.rfind(L"completed", 0) != 0)) {
        return false;
    }

    return true;
}

bool HasCompletedSelectionArtifact(
    const std::filesystem::path& root,
    const std::wstring& selectionAction,
    const std::wstring& currentAnchor
) {
    const std::wstring selectionAnchor =
        NextSelectionAnchorFromActionKey(selectionAction);
    if (selectionAnchor.empty() || currentAnchor.empty()) {
        return false;
    }

    const auto reports = root / L"reports";
    std::error_code ec;
    if (!std::filesystem::is_directory(reports, ec)) {
        return false;
    }

    std::wstring cursor = currentAnchor;
    std::vector<std::wstring> visited;
    constexpr int kMaxSelectionChainDepth = 64;

    for (int depth = 0;
         depth < kMaxSelectionChainDepth;
         ++depth) {
        if (cursor == selectionAnchor) {
            return true;
        }
        if (std::find(
                visited.begin(),
                visited.end(),
                cursor
            ) != visited.end()) {
            return false;
        }
        visited.push_back(cursor);

        std::wstring predecessor;
        bool exactSelectionCheckpoint = false;
        if (!FindCompletedArtifactPredecessor(
                reports,
                cursor,
                selectionAction,
                predecessor,
                exactSelectionCheckpoint
            )) {
            return false;
        }

        if (exactSelectionCheckpoint) {
            return true;
        }
        if (predecessor.empty()) {
            return false;
        }
        if (predecessor == selectionAnchor) {
            return true;
        }
        cursor = predecessor;
    }
    return false;
}

bool HasCompletedTaskArtifact(
    const std::filesystem::path& root,
    const std::wstring& taskId
) {
    if (taskId.empty()) return false;
    const auto path =
        root / L"reports" /
        (L"analysis_" + taskId + L".json");
    if (!std::filesystem::exists(path)) {
        return false;
    }
    const std::wstring artifact =
        ReadUtf8TextFile(path);
    if (artifact.empty()) return false;
    const std::wstring artifactTask =
        TrimText(JsonStringField(
            artifact,
            L"task_id"
        ));
    const std::wstring artifactStatus =
        TrimText(JsonStringField(
            artifact,
            L"status"
        ));
    return artifactTask == taskId &&
           artifactStatus.rfind(
               L"completed",
               0
           ) == 0;
}

bool HasCompletedRecommendedSelectionEvidence(
    const std::filesystem::path& root,
    const std::wstring& recommendedTask,
    const std::wstring& currentAnchor,
    const std::wstring& progress
) {
    if (recommendedTask.empty() ||
        currentAnchor.empty() ||
        JsonArrayFieldHasItems(
            progress,
            L"analysis_in_progress"
        )) {
        return false;
    }

    const std::wstring recommendedAction =
        L"authoritative select_next_after " +
        recommendedTask;

    if (currentAnchor == recommendedTask) {
        return HasExactCompletedSelectionEvidence(
            root,
            recommendedAction,
            currentAnchor,
            progress
        );
    }

    if (!HasCompletedTaskArtifact(
            root,
            recommendedTask
        )) {
        return false;
    }

    return HasCompletedSelectionArtifact(
        root,
        recommendedAction,
        currentAnchor
    );
}

NextActionPlan ResolveNextAction(const ProjectPane& pane) {
    NextActionPlan plan;

    const std::wstring folder = ProjectFolderValue(pane);
    const auto root = CanonicalExistingDir(folder);
    if (root.empty()) {
        plan.blocker = L"project root가 유효하지 않습니다.";
        return plan;
    }

    const auto progressPath =
        root / L"reports" / L"analysis_progress.json";

    if (std::filesystem::exists(progressPath)) {
        const std::wstring progress =
            ReadUtf8TextFile(progressPath);
        if (progress.empty()) {
            plan.blocker =
                L"analysis_progress.json을 읽을 수 없습니다.";
            return plan;
        }

        if (JsonArrayFieldHasItems(
                progress,
                L"analysis_in_progress"
            )) {
            plan.blocker =
                L"analysis_in_progress가 비어 있지 않습니다. "
                L"현재 작업 상태를 먼저 확인해야 합니다.";
            return plan;
        }

        const std::wstring nextVideo =
            TrimText(JsonStringField(
                progress,
                L"next_video"
            ));

        if (nextVideo.empty()) {
            const bool plannedComplete =
                JsonBoolField(
                    progress,
                    L"planned_batches_complete",
                    false
                );
            const bool autoStartNext =
                JsonBoolField(
                    progress,
                    L"auto_start_next",
                    false
                );
            const std::wstring nextAction =
                TrimText(JsonStringField(
                    progress,
                    L"next_action"
                ));
            const std::wstring anchor =
                AwaitAuthoritativeAnchor(nextAction);
            const std::wstring recommendedTask =
                TrimText(JsonStringField(
                    progress,
                    L"recommended_next_task"
                ));
            if (plannedComplete &&
                !autoStartNext &&
                !anchor.empty()) {
                plan.ok = true;
                plan.action =
                    L"authoritative select_next_after " +
                    anchor +
                    (
                        recommendedTask.empty()
                            ? L""
                            : L" | recommended " +
                              recommendedTask
                    );
                plan.memo =
                    L"현재 authoritative checkpoint/evidence/queue를 기준으로 "
                    L"다음 중요 작업은 AI가 직접 선정. " +
                    (
                        recommendedTask.empty()
                            ? L""
                            : L"checkpoint 권장 작업 [" +
                              recommendedTask +
                              L"]을 우선 검토. "
                    ) +
                    L"실행 전 실제 상태를 대조해 "
                    L"완료/진행중/상태불명 작업의 중복 실행을 막고, 방법·도구·"
                    L"검증 순서는 판단 가능한 범위에서 자율 결정. 사용자 확인은 "
                    L"승인이나 필수 정보가 실제로 필요한 경우에만 요청. 완료 후 "
                    L"별개의 후속 작업은 자동 연쇄 시작하지 않음.";
                plan.source = progressPath.wstring();
                return plan;
            }
            plan.blocker =
                L"확인 가능한 authoritative 다음 작업이 없습니다.";
            return plan;
        }

        const auto alreadyDone =
            root / L"reports" /
            (L"analysis_" + nextVideo + L".json");
        if (std::filesystem::exists(alreadyDone)) {
            plan.blocker =
                L"해당 작업의 완료 artifact가 이미 존재합니다. "
                L"checkpoint 갱신 여부를 먼저 확인해야 합니다.";
            return plan;
        }

        plan.ok = true;
        plan.action =
            L"authoritative next_video " + nextVideo;
        plan.memo =
            L"확인된 authoritative 작업 " + nextVideo +
            L" 진행. 시작 전 실제 checkpoint/session/process/artifact/"
            L"tool 상태를 대조하고 완료/진행중/상태불명 작업은 재실행하지 "
            L"않음. 세부 방법·도구·검증 순서는 AI가 자율 판단하고, 사용자 "
            L"확인이 꼭 필요한 경우에만 질문. 완료 후 별개의 후속 작업은 "
            L"자동 연쇄 시작하지 않음.";
        plan.source =
            progressPath.wstring();
        return plan;
    }

    const std::wstring memo =
        TrimText(ProjectTaskValue(pane));
    if (memo.empty()) {
        plan.blocker =
            L"작업 메모 또는 authoritative checkpoint가 없습니다.";
        return plan;
    }

    plan.ok = true;
    plan.action = memo;
    plan.memo = memo;
    plan.source = L"WEB CODER 작업 메모";
    return plan;
}

std::wstring NextActionSignature(
    const ProjectPane& pane,
    const NextActionPlan& plan
) {
    return
        pane.linkedChatUrl + L"|" +
        std::to_wstring(pane.userCount) + L"|" +
        pane.lastAssistantFingerprint + L"|" +
        plan.action;
}

bool ReconcileConfirmedNextActionStart(ProjectPane& pane) {
    if (!pane.nextActionUncertain &&
        !pane.nextActionSendIntentRecorded) {
        return false;
    }
    if (pane.handoffActive ||
        pane.incidentActive ||
        pane.recoveryPending) {
        return false;
    }

    const std::wstring pendingKey =
        pane.pendingNextActionKey;
    if (pendingKey.empty()) return false;

    std::wstring pendingWorkId =
        NextVideoFromActionKey(pendingKey);
    if (pendingWorkId.empty()) {
        pendingWorkId =
            NextSelectionRecommendationFromActionKey(
                pendingKey
            );
    }
    if (pendingWorkId.empty()) return false;

    const AgentDockTaskSnapshot task =
        FindLatestAgentDockTask(pendingWorkId);
    if (!task.found ||
        !task.active ||
        task.title.rfind(L"ExampleProject ", 0) != 0) {
        return false;
    }

    if (pane.nextActionPending && g_main) {
        KillTimer(
            g_main,
            kNextActionSendTimerBase +
                static_cast<UINT_PTR>(pane.index)
        );
    }

    pane.lastNextActionKey = pendingKey;
    if (!pane.pendingNextActionSignature.empty()) {
        pane.lastNextActionSignature =
            pane.pendingNextActionSignature;
    }

    pane.nextActionPending = false;
    pane.nextActionSendIntentRecorded = false;
    pane.nextActionUncertain = false;
    pane.nextActionEnterDispatched = false;
    pane.nextActionAwaitingSendButton = false;
    pane.nextActionSendButtonAttempts = 0;
    pane.nextActionStartedAt = 0;
    pane.nextActionBaselineUsers = -1;
    pane.pendingNextActionSignature.clear();
    pane.pendingNextActionKey.clear();
    pane.nextActionStatus =
        L"RECEIPT_CONFIRMED_BY_ACTIVE_TASK";
    pane.statusDetail =
        L"AgentDock task 시작 확인 · 전송 성공 · " +
        pendingWorkId;
    return true;
}

bool ReconcileResolvedNextAction(ProjectPane& pane) {
    if (!pane.nextActionUncertain &&
        !pane.nextActionSendIntentRecorded) {
        return false;
    }
    if (pane.nextActionPending ||
        pane.handoffActive ||
        pane.incidentActive ||
        pane.recoveryPending) {
        return false;
    }

    const std::wstring staleKey =
        !pane.pendingNextActionKey.empty()
            ? pane.pendingNextActionKey
            : pane.lastNextActionKey;
    const std::wstring staleVideo =
        NextVideoFromActionKey(staleKey);
    const std::wstring selectionAnchor =
        NextSelectionAnchorFromActionKey(staleKey);
    const std::wstring selectionRecommendation =
        NextSelectionRecommendationFromActionKey(
            staleKey
        );
    if (staleVideo.empty() && selectionAnchor.empty()) {
        return false;
    }

    const auto root = CanonicalExistingDir(
        ProjectFolderValue(pane)
    );
    if (root.empty()) return false;

    const auto progressPath =
        root / L"reports" / L"analysis_progress.json";
    const std::wstring progress =
        ReadUtf8TextFile(progressPath);
    if (progress.empty()) return false;

    if (JsonArrayFieldHasItems(
            progress,
            L"analysis_in_progress"
        )) {
        return false;
    }

    const std::wstring currentVideo =
        TrimText(JsonStringField(
            progress,
            L"next_video"
        ));
    const bool terminalComplete =
        currentVideo.empty() &&
        JsonBoolField(
            progress,
            L"planned_batches_complete",
            false
        ) &&
        !TrimText(JsonStringField(
            progress,
            L"next_action"
        )).empty();

    std::wstring resolvedWorkId;
    bool resolvedSelection = false;

    if (!staleVideo.empty()) {
        if (!JsonArrayFieldContainsString(
                progress,
                L"analyzed_new_complete",
                staleVideo
            )) {
            return false;
        }

        const auto staleArtifact =
            root / L"reports" /
            (L"analysis_" + staleVideo + L".json");
        if (!std::filesystem::exists(staleArtifact)) {
            return false;
        }

        if (currentVideo == staleVideo) {
            return false;
        }

        if (currentVideo.empty() && !terminalComplete) {
            return false;
        }

        if (terminalComplete) {
            const AgentDockTaskSnapshot completedTask =
                FindLatestAgentDockTask(staleVideo);
            if (completedTask.found &&
                (completedTask.active ||
                 completedTask.status != L"completed")) {
                return false;
            }
        } else {
            const NextActionPlan currentPlan =
                ResolveNextAction(pane);
            const std::wstring expectedAction =
                L"authoritative next_video " + currentVideo;
            if (!currentPlan.ok ||
                currentPlan.action != expectedAction) {
                return false;
            }
        }
        resolvedWorkId = staleVideo;
    } else {
        if (!terminalComplete) {
            return false;
        }
        const std::wstring currentAnchor =
            AwaitAuthoritativeAnchor(
                TrimText(JsonStringField(
                    progress,
                    L"next_action"
                ))
            );
        if (currentAnchor.empty()) {
            return false;
        }

        if (!selectionRecommendation.empty()) {
            if (!HasCompletedRecommendedSelectionEvidence(
                    root,
                    selectionRecommendation,
                    currentAnchor,
                    progress
                )) {
                return false;
            }
            const AgentDockTaskSnapshot recommendedTask =
                FindLatestAgentDockTask(
                    selectionRecommendation
                );
            if (recommendedTask.found &&
                (recommendedTask.active ||
                 recommendedTask.status != L"completed")) {
                return false;
            }
            resolvedWorkId =
                selectionRecommendation;
            resolvedSelection = true;
        } else {
            const bool exactCurrentSelection =
                currentAnchor == selectionAnchor;
            const bool exactCompletedSelection =
                exactCurrentSelection &&
                HasExactCompletedSelectionEvidence(
                    root,
                    staleKey,
                    currentAnchor,
                    progress
                );
            if (exactCurrentSelection &&
                !exactCompletedSelection) {
                return false;
            }
            const bool completedVideo =
                JsonArrayFieldContainsString(
                    progress,
                    L"analyzed_new_complete",
                    currentAnchor
                );
            const auto selectedVideoArtifact =
                root / L"reports" /
                (L"analysis_" + currentAnchor +
                 L".json");
            const bool completedVideoArtifact =
                completedVideo &&
                std::filesystem::exists(
                    selectedVideoArtifact
                );
            const bool completedSelectionArtifact =
                exactCurrentSelection
                    ? exactCompletedSelection
                    : HasCompletedSelectionArtifact(
                        root,
                        staleKey,
                        currentAnchor
                    );
            if (!completedVideoArtifact &&
                !completedSelectionArtifact) {
                return false;
            }
            const std::wstring ignoredSelectedTaskId =
                exactCurrentSelection
                    ? TrimText(JsonStringField(
                        progress,
                        L"stale_agentdock_task_card"
                    ))
                    : std::wstring{};
            const AgentDockTaskSnapshot selectedTask =
                FindLatestAgentDockTask(
                    currentAnchor,
                    {},
                    ignoredSelectedTaskId
                );
            if (selectedTask.found &&
                (selectedTask.active ||
                 selectedTask.status != L"completed")) {
                return false;
            }
            resolvedWorkId = currentAnchor;
            resolvedSelection = true;
        }
    }

    pane.lastNextActionKey = staleKey;
    if (!pane.pendingNextActionSignature.empty()) {
        pane.lastNextActionSignature =
            pane.pendingNextActionSignature;
    }

    pane.nextActionPending = false;
    pane.nextActionSendIntentRecorded = false;
    pane.nextActionUncertain = false;
    pane.nextActionEnterDispatched = false;
    pane.nextActionAwaitingSendButton = false;
    pane.nextActionSendButtonAttempts = 0;
    pane.nextActionStartedAt = 0;
    pane.nextActionBaselineUsers = -1;
    pane.pendingNextActionSignature.clear();
    pane.pendingNextActionKey.clear();
    pane.nextActionStatus =
        L"RESOLVED_BY_CHECKPOINT";
    pane.statusDetail =
        resolvedSelection
            ? L"선정 작업 완료 확인 · " +
              resolvedWorkId +
              L" · 다음 검토 선택 대기"
            : terminalComplete
            ? L"마지막 분석 완료 확인 · 다음 검토 선택 대기"
            : L"이전 다음 작업 완료 확인 · " +
              currentVideo + L" 대기";
    return true;
}

std::wstring BuildNextActionPrompt(
    const NextActionPlan& plan
) {
    const std::wstring selectionAnchor =
        NextSelectionAnchorFromActionKey(plan.action);
    const std::wstring recommendedTask =
        NextSelectionRecommendationFromActionKey(plan.action);
    const std::wstring directWorkId =
        NextVideoFromActionKey(plan.action);
    if (!selectionAnchor.empty()) {
        return
            L"현재 프로젝트에서 다음으로 가치가 높은 authoritative 작업을 "
            L"하나 선정해 진행하세요. 먼저 실제 checkpoint/session/process/"
            L"artifact/tool 상태를 읽기 전용으로 확인하고 완료된 작업·진행 중 "
            L"작업·실행 여부가 불명확한 작업은 재실행하지 마세요. 선택 기준 "
            L"checkpoint 식별자는 [" + selectionAnchor +
            L"]입니다. " +
            (
                recommendedTask.empty()
                    ? L""
                    : L"현재 checkpoint의 권장 작업은 [" +
                      recommendedTask +
                      L"]입니다. 이 작업이 여전히 미해결이고 현재 근거와 일치하는지 "
                      L"먼저 확인하고, 일치하면 우선 수행하세요. "
            ) +
            L"현재 authoritative checkpoint, evidence, queue, "
            L"handoff/NEXT_SESSION 등 이용 가능한 근거를 대조해 해결되지 않은 "
            L"중요 작업을 AI가 직접 선정하세요. 구현 방법·도구·검증 순서는 현재 "
            L"근거로 판단 가능한 범위에서 스스로 결정하고 사용자에게 사소한 "
            L"선택을 되묻지 마세요. 사용자 확인은 목표나 범위를 바꾸는 중요한 "
            L"선택, 계정·인증, 삭제·배포·비용 등 명시적 승인이 필요한 행위, "
            L"또는 필수 정보가 없어 안전하게 판단할 수 없는 경우에만 요청하세요. "
            L"도구 운용 원칙: " +
            std::wstring(kMachineToolRoutingRule) +
            L" 선정한 작업은 완료 가능한 범위까지 수행하고 관련 artifact/"
            L"checkpoint를 갱신하세요. 별개의 후속 작업은 자동으로 연쇄 시작하지 "
            L"말고 이번 결과와 다음 권장 작업을 보고하세요. 상태가 충돌하거나 "
            L"중복 실행 위험을 배제할 수 없으면 새 실행을 만들지 말고 확인된 "
            L"사실과 남은 불확실성을 보고하세요.";
    }
    const std::wstring workLabel =
        directWorkId.empty() ? plan.action : directWorkId;
    return
        L"현재 프로젝트의 다음 작업을 이어서 진행하세요. 먼저 실제 "
        L"checkpoint/session/process/artifact/tool 상태를 읽기 전용으로 "
        L"확인하고 완료된 작업·진행 중 작업·실행 여부가 불명확한 작업은 "
        L"재실행하지 마세요. 확인된 작업 식별자 또는 힌트는 [" +
        workLabel +
        L"]입니다. 세부 방법·도구·검증 순서는 현재 근거로 판단 가능한 "
        L"범위에서 AI가 스스로 결정해 진행하고 사용자에게 불필요한 선택을 "
        L"되묻지 마세요. 사용자 확인은 목표나 범위를 바꾸는 중요한 선택, "
        L"계정·인증, 삭제·배포·비용 등 명시적 승인이 필요한 행위, 또는 필수 "
        L"정보가 없어 안전하게 판단할 수 없는 경우에만 요청하세요. 도구 운용 원칙: " +
        std::wstring(kMachineToolRoutingRule) +
        L" 이 작업은 완료 가능한 범위까지 수행하고 관련 artifact/checkpoint를 갱신하세요. "
        L"별개의 후속 작업은 자동으로 연쇄 시작하지 말고 이번 결과와 다음 권장 "
        L"작업을 보고하세요. 상태가 충돌하거나 중복 실행 위험을 배제할 수 없으면 "
        L"새 실행을 만들지 말고 확인된 사실과 남은 불확실성을 보고하세요.";
}



void UpdateBridgeStatus(ProjectPane& pane) {
    const std::wstring folder = ProjectFolderValue(pane);
    if (folder.empty()) {
        pane.bridgeStatus = L"ROOT 미지정";
    } else {
        const auto root = CanonicalExistingDir(folder);
        pane.bridgeStatus = root.empty() ? L"ROOT 오류" : L"READY";
    }
    if (pane.bridgeButton) EnableWindow(pane.bridgeButton, pane.bridgeStatus == L"READY");
}

void WriteProjectManifest(ProjectPane& pane) {
    if (pane.projectId.empty()) return;
    const std::wstring folder = ProjectFolderValue(pane);
    const std::wstring url = pane.linkedChatUrl;
    const std::wstring name = pane.projectName;
    const std::wstring task = ProjectTaskValue(pane);
    std::wstring manifest =
        L"schema=3\n"
        L"project_id=" + pane.projectId + L"\n"
        L"generation=" + std::to_wstring(pane.generation) + L"\n"
        L"name=" + name + L"\n"
        L"root=" + folder + L"\n"
        L"chat_url=" + url + L"\n"
        L"task=" + task + L"\n"
        L"handoff_active=" + std::wstring(pane.handoffActive ? L"1" : L"0") + L"\n"
        L"handoff_candidate=" + pane.handoffCandidateUrl + L"\n"
        L"incident_active=" + std::wstring(pane.incidentActive ? L"1" : L"0") + L"\n"
        L"incident_id=" + pane.incidentId + L"\n"
        L"incident_tool=" + pane.incidentTool + L"\n"
        L"incident_status=" + pane.incidentStatus + L"\n"
        L"recovery_chat=" + pane.recoveryChatUrl + L"\n";
    WriteUtf8File(BridgeProjectDir(pane) / L"project.txt", manifest);
}

struct BridgeResult {
    bool launched = false;
    bool timedOut = false;
    DWORD exitCode = static_cast<DWORD>(-1);
    std::wstring output;
    std::wstring sessionId;
    std::filesystem::path receipt;
    std::wstring error;
};

BridgeResult RunBridgeCommand(
    ProjectPane& pane,
    const std::filesystem::path& requestedCwd,
    const std::wstring& command
) {
    BridgeResult result;
    const auto root = CanonicalExistingDir(ProjectFolderValue(pane));
    std::error_code ec;
    const auto cwd = std::filesystem::weakly_canonical(requestedCwd, ec);
    if (root.empty() || ec || cwd.empty() || !PathWithin(root, cwd)) {
        result.error = L"project root 밖 실행은 거부됩니다.";
        return result;
    }

    const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
    result.sessionId = L"s-" + std::to_wstring(stamp);

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE readPipe = nullptr;
    HANDLE writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &sa, 0)) {
        result.error = L"stdout pipe 생성 실패";
        return result;
    }
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = writePipe;
    si.hStdError = writePipe;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    PROCESS_INFORMATION pi{};
    std::wstring cmdLine = L"cmd.exe /d /s /c \"" + command + L"\"";
    std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back(L'\0');

    BOOL created = CreateProcessW(
        nullptr,
        mutableCmd.data(),
        nullptr,
        nullptr,
        TRUE,
        CREATE_NO_WINDOW,
        nullptr,
        cwd.c_str(),
        &si,
        &pi
    );
    CloseHandle(writePipe);

    if (!created) {
        CloseHandle(readPipe);
        result.error = L"CreateProcess 실패: " + std::to_wstring(GetLastError());
        return result;
    }

    result.launched = true;
    DWORD wait = WaitForSingleObject(pi.hProcess, 5000);
    if (wait == WAIT_TIMEOUT) {
        result.timedOut = true;
        TerminateProcess(pi.hProcess, 124);
        WaitForSingleObject(pi.hProcess, 2000);
    }
    GetExitCodeProcess(pi.hProcess, &result.exitCode);

    std::string bytes;
    std::array<char, 4096> buffer{};
    DWORD got = 0;
    while (ReadFile(readPipe, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr) && got > 0) {
        if (bytes.size() + got > 65536) break;
        bytes.append(buffer.data(), buffer.data() + got);
    }

    if (!bytes.empty()) {
        int needed = MultiByteToWideChar(CP_OEMCP, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
        result.output.resize(static_cast<size_t>(needed));
        MultiByteToWideChar(CP_OEMCP, 0, bytes.data(), static_cast<int>(bytes.size()), result.output.data(), needed);
        result.output = TrimText(result.output);
    }

    CloseHandle(readPipe);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    result.receipt = BridgeProjectDir(pane) / L"receipts" / (result.sessionId + L".txt");
    std::wstring receipt =
        L"schema=1\n"
        L"project_id=" + pane.projectId + L"\n"
        L"session_id=" + result.sessionId + L"\n"
        L"scope=project_root_only\n"
        L"cwd=" + cwd.wstring() + L"\n"
        L"command=" + command + L"\n"
        L"status=" + (result.timedOut ? std::wstring(L"timeout") : std::wstring(L"completed")) + L"\n"
        L"exit_code=" + std::to_wstring(result.exitCode) + L"\n"
        L"output=" + result.output + L"\n";
    WriteUtf8File(result.receipt, receipt);
    return result;
}

void RunBridgeProbe(ProjectPane& pane) {
    UpdateBridgeStatus(pane);
    if (pane.bridgeStatus != L"READY") {
        MessageBoxW(g_main, L"먼저 유효한 프로젝트 폴더를 선택해 주세요.", L"Project Bridge", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const auto root = CanonicalExistingDir(GetText(pane.folderEdit));

    bool boundaryPass = true;
    const auto outside = root.parent_path();
    if (!outside.empty() && outside != root) {
        BridgeResult outsideProbe = RunBridgeCommand(pane, outside, L"cd");
        boundaryPass =
            !outsideProbe.launched &&
            outsideProbe.error == L"project root 밖 실행은 거부됩니다.";
    }
    if (!boundaryPass) {
        pane.bridgeStatus = L"BOUNDARY FAIL";
        MessageBoxW(
            g_main,
            L"Project Bridge root 경계 self-test가 실패했습니다. 실제 명령은 실행하지 않습니다.",
            L"Project Bridge",
            MB_OK | MB_ICONERROR
        );
        return;
    }

    BridgeResult result = RunBridgeCommand(pane, root, L"cd");
    if (!result.launched) {
        pane.bridgeStatus = L"ERROR";
        MessageBoxW(g_main, result.error.c_str(), L"Project Bridge", MB_OK | MB_ICONERROR);
        return;
    }
    pane.lastBridgeReceipt = result.receipt.wstring();
    pane.bridgeStatus = result.timedOut || result.exitCode != 0 ? L"ERROR" : L"READY";
    std::wstring message =
        L"Project Bridge read-only probe\n\n"
        L"project_id: " + pane.projectId + L"\n"
        L"root: " + root.wstring() + L"\n"
        L"session: " + result.sessionId + L"\n"
        L"boundary: PASS (outside-root launch refused)\n"
        L"exit: " + std::to_wstring(result.exitCode) + L"\n"
        L"receipt: " + result.receipt.wstring() + L"\n\n"
        L"출력: " + result.output;
    MessageBoxW(g_main, message.c_str(), L"Project Bridge PASS", MB_OK | MB_ICONINFORMATION);
}

const wchar_t* StateName(BrowserState state) {
    switch (state) {
    case BrowserState::Ready: return L"READY";
    case BrowserState::Generating: return L"GENERATING";
    case BrowserState::StalledSuspected: return L"STALLED?";
    case BrowserState::Complete: return L"COMPLETE";
    case BrowserState::TurnTimeout: return L"TURN_TIMEOUT";
    case BrowserState::StreamError: return L"STREAM_ERROR";
    case BrowserState::LoadError: return L"LOAD_ERROR";
    case BrowserState::BrowserFailed: return L"BROWSER_FAILED";
    case BrowserState::LoginRequired: return L"LOGIN_REQUIRED";
    case BrowserState::ConversationLimit: return L"CONVERSATION_LIMIT";
    default: return L"UNKNOWN";
    }
}

BrowserState ParseState(const std::wstring& value) {
    if (value == L"READY") return BrowserState::Ready;
    if (value == L"GENERATING") return BrowserState::Generating;
    if (value == L"COMPLETE") return BrowserState::Complete;
    if (value == L"TURN_TIMEOUT") return BrowserState::TurnTimeout;
    if (value == L"STREAM_ERROR") return BrowserState::StreamError;
    if (value == L"LOAD_ERROR") return BrowserState::LoadError;
    if (value == L"LOGIN_REQUIRED") return BrowserState::LoginRequired;
    if (value == L"CONVERSATION_LIMIT") return BrowserState::ConversationLimit;
    return BrowserState::Unknown;
}

std::wstring UrlDecode(const std::wstring& encoded) {
    std::string bytes;
    for (size_t i = 0; i < encoded.size(); ++i) {
        wchar_t ch = encoded[i];
        if (ch == L'%' && i + 2 < encoded.size()) {
            auto hex = [](wchar_t c) -> int {
                if (c >= L'0' && c <= L'9') return c - L'0';
                if (c >= L'a' && c <= L'f') return c - L'a' + 10;
                if (c >= L'A' && c <= L'F') return c - L'A' + 10;
                return -1;
            };
            int hi = hex(encoded[i + 1]);
            int lo = hex(encoded[i + 2]);
            if (hi >= 0 && lo >= 0) {
                bytes.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        if (ch <= 0x7f) bytes.push_back(static_cast<char>(ch));
    }
    if (bytes.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    std::wstring out(needed, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), out.data(), needed);
    return out;
}

std::wstring JsonStringPayload(const wchar_t* raw) {
    if (!raw) return {};
    std::wstring value(raw);
    if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"') {
        value = value.substr(1, value.size() - 2);
    }
    std::wstring out;
    out.reserve(value.size());
    for (size_t i = 0; i < value.size(); ++i) {
        wchar_t c = value[i];
        if (c == L'\\' && i + 1 < value.size()) {
            wchar_t n = value[++i];
            switch (n) {
            case L'\\': out.push_back(L'\\'); break;
            case L'"': out.push_back(L'"'); break;
            case L'n': out.push_back(L'\n'); break;
            case L'r': out.push_back(L'\r'); break;
            case L't': out.push_back(L'\t'); break;
            default: out.push_back(n); break;
            }
        } else {
            out.push_back(c);
        }
    }
    return out;
}

std::vector<std::wstring> Split(const std::wstring& value, wchar_t delimiter) {
    std::vector<std::wstring> result;
    size_t start = 0;
    while (true) {
        size_t pos = value.find(delimiter, start);
        if (pos == std::wstring::npos) {
            result.push_back(value.substr(start));
            break;
        }
        result.push_back(value.substr(start, pos - start));
        start = pos + 1;
    }
    return result;
}

std::wstring JsQuote(const std::wstring& input) {
    std::wstring out = L"'";
    for (wchar_t c : input) {
        switch (c) {
        case L'\\': out += L"\\\\"; break;
        case L'\'': out += L"\\'"; break;
        case L'\r': out += L"\\r"; break;
        case L'\n': out += L"\\n"; break;
        case 0x2028: out += L"\\u2028"; break;
        case 0x2029: out += L"\\u2029"; break;
        default: out.push_back(c); break;
        }
    }
    out += L"'";
    return out;
}

std::wstring JsonQuote(const std::wstring& input) {
    std::wstring out = L"\"";
    for (wchar_t c : input) {
        switch (c) {
        case L'\\': out += L"\\\\"; break;
        case L'\"': out += L"\\\""; break;
        case L'\b': out += L"\\b"; break;
        case L'\f': out += L"\\f"; break;
        case L'\r': out += L"\\r"; break;
        case L'\n': out += L"\\n"; break;
        case L'\t': out += L"\\t"; break;
        case 0x2028: out += L"\\u2028"; break;
        case 0x2029: out += L"\\u2029"; break;
        default:
            if (c < 0x20) {
                wchar_t buf[7]{};
                swprintf_s(
                    buf,
                    L"\\u%04X",
                    static_cast<unsigned int>(c)
                );
                out += buf;
            } else {
                out.push_back(c);
            }
            break;
        }
    }
    out += L"\"";
    return out;
}

std::wstring InspectScript() {
    return LR"RECOVERY_JS((() => {
const visible = (el) => {
  if (!el) return false;
  const s = getComputedStyle(el);
  return s.display !== 'none' && s.visibility !== 'hidden' && el.getClientRects().length > 0;
};
const inViewport = (el) => {
  const r = el.getBoundingClientRect();
  return r.bottom > 0 && r.right > 0 &&
    r.top < window.innerHeight && r.left < window.innerWidth;
};
const norm = (v) => String(v || '').replace(/\s+/gu, ' ').trim();
const body = norm(document.body ? document.body.innerText : '');
const buttons = [...document.querySelectorAll('button,[role="button"]')].filter(visible);
const buttonTexts = buttons.map((b) => norm(b.innerText || b.textContent || b.getAttribute('aria-label') || b.getAttribute('title')));
const composer = [...document.querySelectorAll(
  '#prompt-textarea,[data-testid="composer-text-input"],[contenteditable="true"][role="textbox"],.ProseMirror[contenteditable="true"],textarea'
)].find((el) => visible(el) && !el.closest('[aria-hidden="true"]'));
const stopCandidates = [
  ...document.querySelectorAll(
    'button[data-testid="stop-button"],button[aria-label="Stop generating"],button[aria-label="Stop streaming"],button[aria-label="Stop"],button[aria-label="중지"],button[aria-label="정지"],button[aria-label="응답 중지"],button[aria-label="생성 중지"]'
  ),
  ...buttons.filter((button) => {
    const text = norm(
      button.innerText ||
      button.textContent ||
      button.getAttribute('aria-label') ||
      button.getAttribute('title')
    );
    return /^(Stop|Stop generating|Stop streaming|중지|정지|응답 중지|생성 중지)$/i.test(text);
  })
].filter(visible);
const userNodes = [...document.querySelectorAll('[data-message-author-role="user"]')];
const assistantNodes = [...document.querySelectorAll('[data-message-author-role="assistant"]')];
const users = userNodes.length;
const assistants = assistantNodes.length;
const turnNodes = [...document.querySelectorAll(
  '[data-testid^="conversation-turn"],main article,article[data-testid*="conversation-turn"]'
)].filter(visible);
const orderedRoleNodes = [...document.querySelectorAll(
  '[data-message-author-role="user"],[data-message-author-role="assistant"]'
)].filter(visible);
const roleNodes =
  orderedRoleNodes.length > 0
    ? orderedRoleNodes
    : [...userNodes, ...assistantNodes].filter(visible);
const conversationNodes =
  turnNodes.length > 0 ? turnNodes : roleNodes;
const latestConversationNode =
  conversationNodes.at(-1) || null;
const conversationOwner = (element) =>
  conversationNodes.find((node) =>
    node === element ||
    (typeof node.contains === 'function' &&
     node.contains(element))
  ) || null;
const stop = stopCandidates.find((button) => {
  const owner = conversationOwner(button);
  return !owner || owner === latestConversationNode;
});
const conversationTurnCount = conversationNodes.length;
const terminalConversationVisible =
  assistants > 0 ||
  (users === 0 &&
   assistants === 0 &&
   conversationTurnCount > 0);
const measuredConversationChars = conversationNodes.reduce((sum, node) =>
  sum + norm(node.innerText || node.textContent || '').length, 0);
const conversationTextChars = measuredConversationChars > 0
  ? measuredConversationChars
  : body.length;
const lastAssistantText = norm(
  assistantNodes.at(-1)?.innerText ||
  assistantNodes.at(-1)?.textContent ||
  latestConversationNode?.innerText ||
  latestConversationNode?.textContent ||
  ''
);
let assistantHash = 2166136261 >>> 0;
for (let i = 0; i < lastAssistantText.length; i += 1) {
  assistantHash ^= lastAssistantText.charCodeAt(i);
  assistantHash = Math.imul(assistantHash, 16777619) >>> 0;
}
const assistantFingerprint = String(lastAssistantText.length) + ':' + assistantHash.toString(16);
const retryOwner = conversationOwner;
const retryButtons = buttons.filter((b) => {
  if (!inViewport(b)) return false;
  const t = norm(
    b.innerText ||
    b.textContent ||
    b.getAttribute('aria-label') ||
    b.getAttribute('title')
  );
  if (!/^(다시 시도|다시 시도하기|Retry|Try again)$/i.test(t)) {
    return false;
  }
  const owner = retryOwner(b);
  return !owner || owner === latestConversationNode;
});
const retryVisible = retryButtons.length > 0;
const retryContexts = retryButtons.map((button) => {
  const owner = retryOwner(button);
  let node = button;
  let best = '';
  for (let i = 0; i < 7 && node; i += 1) {
    const text = norm(node.innerText || node.textContent || '');
    if (text && text.length <= 1200) best = text;
    if (node === owner) break;
    node = node.parentElement;
  }
  return best;
});
const errorSurface = norm(retryContexts.join(' | '));

const streamError =
  /stream cache expired/i.test(errorSurface) ||
  /resume stream unavailable/i.test(errorSurface) ||
  /resume.*stream.*unavailable/i.test(errorSurface) ||
  /stream.*unavailable/i.test(errorSurface) ||
  /chatgpt stream recovery polling timed out/i.test(errorSurface) ||
  /stream recovery(?: polling)? timed out/i.test(errorSurface) ||
  /recovery polling timed out/i.test(errorSurface) ||
  /error (while|when) streaming/i.test(errorSurface) ||
  /stream(ing)? (error|failed|failure)/i.test(errorSurface) ||
  /응답 스트림.*(오류|만료|실패|사용 불가)/i.test(errorSurface);

const timeoutText =
  errorSurface.includes('메시지 전송 시간이 초과되었습니다') ||
  errorSurface.includes('메시지 전달 시간이 초과되었습니다') ||
  /message (sending|send) timed out/i.test(errorSurface) ||
  /message delivery timed out/i.test(errorSurface) ||
  /request timed out/i.test(errorSurface);

const loadError =
  errorSurface.includes('이 ChatGPT 대화를 불러올 수 없습니다') ||
  errorSurface.includes('대화를 불러올 수 없습니다') ||
  /failed to load conversation/i.test(errorSurface) ||
  /unable to load conversation/i.test(errorSurface);
const login =
  !![...document.querySelectorAll('a[href*="/auth/login"],button[data-testid="login-button"]')].find(visible) ||
  buttonTexts.some((t) => /^(로그인|Log in|Sign in)$/i.test(t));
const limitButtonVisible = buttonTexts.some((t) =>
  /^(새 대화 시작|새 채팅 시작|Start new chat)$/i.test(t)
);
const conversationLimit =
  body.includes('이 대화의 최대 길이에 도달') ||
  body.includes('새 채팅을 시작해 계속 이야기할 수 있습니다') ||
  body.includes('대화 한도') ||
  /this conversation is too long/i.test(body) ||
  /start a new chat to continue/i.test(body) ||
  (limitButtonVisible &&
   (body.includes('최대 길이') || body.includes('계속 이야기할 수 있습니다')));
const handoffStarterMarkerVisible =
  body.includes('WEB CODER 안전 인계') &&
  body.includes('로컬 handoff package:');
let handoffCandidateGeneration = '';
let handoffCandidateProject = '';
if (handoffStarterMarkerVisible) {
  const handoffHeader = body.match(
    /이 대화는 프로젝트\s+'([^']+)'\s*의\s*Generation\s+(\d+)\s+candidate/i
  );
  if (handoffHeader) {
    handoffCandidateProject = handoffHeader[1] || '';
    handoffCandidateGeneration = handoffHeader[2] || '';
  }
}

let toolSignal = '';
if (/path is outside allowed roots/i.test(lastAssistantText)) {
  toolSignal = 'DS_ROOT_BLOCKED';
} else if (
  /(devspace|open_workspace)/i.test(lastAssistantText) &&
  /(time[ -]?out|timed out|timeout)/i.test(lastAssistantText)
) {
  toolSignal = 'DS_TIMEOUT';
} else if (
  /agentdock/i.test(lastAssistantText) &&
  /(unavailable|disconnected|connection|timeout|timed out)/i.test(lastAssistantText)
) {
  toolSignal = 'AD_ERROR';
}

let state = 'UNKNOWN';
if (conversationLimit) state = 'CONVERSATION_LIMIT';
else if (streamError && retryVisible) state = 'STREAM_ERROR';
else if (stop && composer) state = 'GENERATING';
else if (timeoutText && retryVisible) state = 'TURN_TIMEOUT';
else if (loadError && retryVisible) state = 'LOAD_ERROR';
else if (login) state = 'LOGIN_REQUIRED';
else if (composer && terminalConversationVisible) state = 'COMPLETE';
else if (composer) state = 'READY';
return [
  state,
  String(users),
  String(assistants),
  encodeURIComponent(location.href),
  assistantFingerprint,
  toolSignal,
  String(conversationTextChars),
  String(conversationTurnCount),
  stop ? '1' : '0',
  handoffStarterMarkerVisible ? '1' : '0',
  handoffCandidateGeneration,
  encodeURIComponent(handoffCandidateProject)
].join('|');
})())RECOVERY_JS";
}


std::wstring StreamWatchScript() {
    return LR"RECOVERY_JS((() => {
if (window.__webCoderStreamWatchInstalled) return 'ALREADY';
window.__webCoderStreamWatchInstalled = true;

const notify = () => {
  clearTimeout(window.__webCoderStreamWatchTimer);
  window.__webCoderStreamWatchTimer =
    setTimeout(() => {
      try {
        window.chrome.webview.postMessage('STATE_DIRTY');
      } catch (_) {}
    }, 60);
};

const start = () => {
  if (!document.documentElement) {
    setTimeout(start, 25);
    return;
  }

  const observer = new MutationObserver(notify);
  observer.observe(
    document.documentElement,
    {
      subtree: true,
      childList: true,
      characterData: true,
      attributes: true
    }
  );

  notify();
};

start();
return 'INSTALLED';
})())RECOVERY_JS";
}


bool CanConnectLocal(unsigned short port) {
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;

    u_long nonBlocking = 1;
    ioctlsocket(s, FIONBIO, &nonBlocking);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    int rc = connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    if (rc == SOCKET_ERROR && WSAGetLastError() != WSAEWOULDBLOCK) {
        closesocket(s);
        return false;
    }

    fd_set wfds;
    FD_ZERO(&wfds);
    FD_SET(s, &wfds);
    timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = 300000;
    rc = select(0, nullptr, &wfds, nullptr, &tv);
    bool ok = false;
    if (rc > 0 && FD_ISSET(s, &wfds)) {
        int error = 0;
        int len = sizeof(error);
        getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&error), &len);
        ok = error == 0;
    }
    closesocket(s);
    return ok;
}

std::wstring FreeSpaceText() {
    ULARGE_INTEGER available{}, total{}, freeTotal{};
    if (!GetDiskFreeSpaceExW(L"C:\\", &available, &total, &freeTotal)) return L"확인 실패";
    double gb = static_cast<double>(available.QuadPart) / (1024.0 * 1024.0 * 1024.0);
    std::wstringstream ss;
    ss << std::fixed << std::setprecision(1) << gb << L" GB 여유";
    if (gb < 20.0) ss << L" · 주의";
    else ss << L" · 정상";
    return ss.str();
}

void UpdateToolRow(int index, const std::wstring& text) {
    if (index >= 0 && index < static_cast<int>(g_tools.size())) {
        SetWindowTextW(g_tools[index].status, text.c_str());
    }
}

void RefreshOverview() {
    UpdateToolRow(
        0,
        L"WebView2 " + g_browserVersion +
        L" · Sentinel 10초 · 프로젝트 " +
        std::to_wstring(g_visibleProjectCount) + L"개" +
        L" · 도구 접기 " + g_toolFolderStatus
    );
    std::wstring bridge =
        L"P1 " + g_projects[0].bridgeStatus;
    if (g_visibleProjectCount >= 2) {
        bridge += L" · P2 " + g_projects[1].bridgeStatus;
    } else {
        bridge += L" · P2 보존(비활성)";
    }
    UpdateToolRow(1, bridge);
    UpdateToolRow(2, CanConnectLocal(18767) ? L"127.0.0.1:18767 응답" : L"응답 없음");
    UpdateToolRow(3, CanConnectLocal(7676) ? L"127.0.0.1:7676 응답" : L"응답 없음");
    UpdateToolRow(4, L"외부 MCP 복구 통로 · 필요 시 다른 정상 도구로 전환");
    UpdateToolRow(5, FreeSpaceText());
    UpdateToolRow(
        6,
        L"권장: 프로젝트 ▼ > Codex Chrome으로 일반 Chrome에 같은 Chat을 연 뒤 Chrome 첨부"
    );
}

void RunRepair(const wchar_t* name) {
    std::filesystem::path path = std::filesystem::path(g_appDir) / L"repairs" / (std::wstring(name) + L".cmd");
    if (!std::filesystem::exists(path)) {
        std::wstring msg = L"자동 복구 명령이 설정되지 않았습니다.\n\n";
        msg += path.wstring();
        msg += L"\n\n테스트판은 임의의 서비스 재시작을 하지 않습니다.";
        MessageBoxW(g_main, msg.c_str(), L"WEB CODER · 복구 슬롯", MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::wstring question = L"다음 사용자 정의 복구 스크립트를 실행하시겠습니까?\n\n" + path.wstring();
    if (MessageBoxW(g_main, question.c_str(), L"복구 확인", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    ShellExecuteW(g_main, L"open", path.c_str(), nullptr, g_appDir.c_str(), SW_SHOWNORMAL);
}

std::wstring BrowseForFolder(HWND owner) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) return {};
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    if (FAILED(dialog->Show(owner))) return {};
    ComPtr<IShellItem> item;
    if (FAILED(dialog->GetResult(&item))) return {};
    PWSTR path = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return {};
    std::wstring result(path);
    CoTaskMemFree(path);
    return result;
}

void SaveProject(ProjectPane& pane) {
    std::wstring section = ProjectSection(pane.index);
    if (pane.projectId.empty()) pane.projectId = GenerateProjectId();
    if (!pane.renaming) {
        std::wstring visibleName = TrimText(GetText(pane.nameEdit));
        if (!visibleName.empty()) pane.projectName = visibleName;
    }
    IniWrite(section.c_str(), L"ProjectId", pane.projectId);
    IniWrite(section.c_str(), L"Generation", std::to_wstring(std::max(1, pane.generation)));
    IniWrite(section.c_str(), L"Name", pane.projectName);
    IniWrite(section.c_str(), L"Folder", ProjectFolderValue(pane));
    IniWrite(section.c_str(), L"Url", pane.linkedChatUrl);
    IniWrite(section.c_str(), L"Task", EscapeIniMultiline(ProjectTaskValue(pane)));
    IniWrite(section.c_str(), L"SessionAnomalyCount", std::to_wstring(std::max(0, pane.sessionAnomalyCount)));
    IniWrite(section.c_str(), L"ConversationLimitReached", pane.conversationLimitReached ? L"1" : L"0");
    IniWrite(section.c_str(), L"RecoveryEpisodeSerial", std::to_wstring(std::max(0, pane.recoveryEpisodeSerial)));
    IniWrite(section.c_str(), L"RecoveryEpisodeOpen", pane.recoveryEpisodeOpen ? L"1" : L"0");
    IniWrite(section.c_str(), L"RecoveryHealthyEvidenceCount", std::to_wstring(std::max(0, pane.recoveryHealthyEvidenceCount)));
    IniWrite(section.c_str(), L"LastRecoverySignature", pane.lastRecoverySignature);
    IniWrite(section.c_str(), L"LastAutoRecoverySignature", pane.lastAutoRecoverySignature);
    IniWrite(section.c_str(), L"HandoffActive", pane.handoffActive ? L"1" : L"0");
    IniWrite(section.c_str(), L"HandoffId", pane.handoffId);
    IniWrite(section.c_str(), L"HandoffSourceUrl", pane.handoffSourceUrl);
    IniWrite(section.c_str(), L"HandoffCandidateUrl", pane.handoffCandidateUrl);
    IniWrite(section.c_str(), L"HandoffStarterSent", pane.handoffStarterSent ? L"1" : L"0");
    IniWrite(section.c_str(), L"HandoffSendIntentRecorded", pane.handoffSendIntentRecorded ? L"1" : L"0");
    IniWrite(section.c_str(), L"HandoffAutoStarterAttempted", pane.handoffAutoStarterAttempted ? L"1" : L"0");
    IniWrite(section.c_str(), L"HandoffReceiptConfirmed", pane.handoffReceiptConfirmed ? L"1" : L"0");
    IniWrite(section.c_str(), L"HandoffUncertain", pane.handoffUncertain ? L"1" : L"0");
    IniWrite(section.c_str(), L"HandoffBaselineUsers", std::to_wstring(pane.handoffBaselineUsers));
    IniWrite(section.c_str(), L"HandoffBaselineTurns", std::to_wstring(pane.handoffBaselineTurns));
    IniWrite(section.c_str(), L"HandoffStartedAt", std::to_wstring(pane.handoffStartedAt));

    IniWrite(section.c_str(), L"IncidentActive", pane.incidentActive ? L"1" : L"0");
    IniWrite(section.c_str(), L"IncidentId", pane.incidentId);
    IniWrite(section.c_str(), L"IncidentTool", pane.incidentTool);
    IniWrite(section.c_str(), L"IncidentStatus", pane.incidentStatus);
    IniWrite(section.c_str(), L"RecoverySourceUrl", pane.recoverySourceUrl);
    IniWrite(section.c_str(), L"RecoveryChatUrl", pane.recoveryChatUrl);
    IniWrite(section.c_str(), L"RecoveryStarterSent", pane.recoveryStarterSent ? L"1" : L"0");
    IniWrite(section.c_str(), L"RecoverySendIntentRecorded", pane.recoverySendIntentRecorded ? L"1" : L"0");
    IniWrite(section.c_str(), L"RecoveryReceiptConfirmed", pane.recoveryReceiptConfirmed ? L"1" : L"0");
    IniWrite(section.c_str(), L"RecoveryUncertain", pane.recoveryUncertain ? L"1" : L"0");
    IniWrite(section.c_str(), L"RecoveryVerified", pane.recoveryVerified ? L"1" : L"0");
    IniWrite(section.c_str(), L"RecoveryContinueSent", pane.recoveryContinueSent ? L"1" : L"0");
    IniWrite(section.c_str(), L"RecoveryContinueSendIntentRecorded", pane.recoveryContinueSendIntentRecorded ? L"1" : L"0");
    IniWrite(section.c_str(), L"RecoveryContinueUncertain", pane.recoveryContinueUncertain ? L"1" : L"0");
    IniWrite(section.c_str(), L"RecoverySessionBaselineUsers", std::to_wstring(pane.recoverySessionBaselineUsers));
    IniWrite(section.c_str(), L"RecoveryContinueBaselineUsers", std::to_wstring(pane.recoveryContinueBaselineUsers));

    IniWrite(section.c_str(), L"NextActionSendIntentRecorded", pane.nextActionSendIntentRecorded ? L"1" : L"0");
    IniWrite(section.c_str(), L"NextActionUncertain", pane.nextActionUncertain ? L"1" : L"0");
    IniWrite(section.c_str(), L"NextActionBaselineUsers", std::to_wstring(pane.nextActionBaselineUsers));
    IniWrite(section.c_str(), L"LastNextActionSignature", pane.lastNextActionSignature);
    IniWrite(section.c_str(), L"PendingNextActionSignature", pane.pendingNextActionSignature);
    IniWrite(section.c_str(), L"LastNextActionKey", pane.lastNextActionKey);
    IniWrite(section.c_str(), L"PendingNextActionKey", pane.pendingNextActionKey);
    IniWrite(section.c_str(), L"NextActionStatus", pane.nextActionStatus);

    UpdateBridgeStatus(pane);
    WriteProjectManifest(pane);
}


std::wstring BuildUserFacingTaskMemo(const ProjectPane& pane) {
    const ProjectWorkSnapshot work =
        ReadProjectWorkSnapshot(pane);
    const std::wstring summary =
        BuildUserFacingSummary(pane, work);

    std::wstring workLine = L"작업: ";
    if (work.task.found) {
        workLine +=
            work.task.active
                ? L"AgentDock 진행 중"
                : work.task.status == L"completed"
                    ? L"AgentDock 완료"
                    : L"AgentDock " + work.task.status;
        if (work.task.totalSteps > 0) {
            workLine +=
                L" · " +
                std::to_wstring(work.task.completedSteps) +
                L"/" +
                std::to_wstring(work.task.totalSteps);
        }
        const std::wstring currentWork =
            !work.activeWorkId.empty()
                ? work.activeWorkId
                : L"";
        if (!currentWork.empty()) {
            workLine += L" · " + currentWork;
        } else if (!work.task.title.empty()) {
            workLine += L" · " + work.task.title;
        }
        if (work.task.active &&
            !work.nextVideo.empty() &&
            work.nextVideo != currentWork) {
            workLine +=
                L" · 다음 " + work.nextVideo + L" 준비됨";
        }
        if (!work.task.currentStepTitle.empty()) {
            workLine +=
                L" · 현재 " +
                work.task.currentStepTitle;
        }
    } else if (!work.nextVideo.empty()) {
        workLine +=
            L"authoritative next_video " +
            work.nextVideo;
        if (work.inProgress) {
            workLine += L" · checkpoint 진행 중";
        } else if (work.analysisExists) {
            workLine += L" · analysis artifact 있음";
        } else {
            workLine += L" · 미시작";
        }
    } else if (work.plannedComplete) {
        workLine += L"계획된 분석 batch 완료";
        if (!work.nextAction.empty()) {
            workLine +=
                L" · 다음 검토 " +
                work.nextAction;
        }
    } else if (work.hasProgress) {
        workLine += L"checkpoint는 있으나 다음 대상 미정";
    } else {
        const std::wstring existing =
            TrimText(ProjectTaskValue(pane));
        workLine +=
            existing.empty()
                ? L"지정된 작업 없음"
                : L"기존 메모 유지";
    }

    const std::wstring session =
        SessionLengthDetail(pane);
    const std::wstring diagnostics =
        BuildTechnicalStatusLine(pane);
    const std::wstring safety =
        L"안전: 자동 안전복구 " +
        std::wstring(g_autoSafeRecovery ? L"켬" : L"끔") +
        L" · Retry/Reload/원래 작업 재전송 없음 · "
        L"불확실하면 UNKNOWN_NO_REPLAY";

    return
        L"현재 상황: " + summary +
        L"\r\n" + workLine +
        L"\r\n" + session +
        L"\r\n" + diagnostics +
        L"\r\n" + safety;
}

void RefreshUserFacingTaskMemo(ProjectPane& pane) {
    if (!pane.taskEdit) return;

    const std::wstring memo =
        BuildUserFacingTaskMemo(pane);
    if (memo.empty()) return;

    if (GetText(pane.taskEdit) == memo) {
        RefreshTaskTooltipText(pane);
        return;
    }

    SetWindowTextW(
        pane.taskEdit,
        memo.c_str()
    );
    RefreshTaskTooltipText(pane);

    const std::wstring section =
        ProjectSection(pane.index);
    IniWrite(
        section.c_str(),
        L"Task",
        memo
    );
    WriteProjectManifest(pane);
}



bool IsRecoveryHealthyState(BrowserState state) {
    return
        state == BrowserState::Generating ||
        state == BrowserState::Ready ||
        state == BrowserState::Complete;
}

bool AdvanceRecoveryEpisodeLifecycle(ProjectPane& pane) {
    bool changed = false;

    if (IsAutoRecoverableState(pane.state)) {
        if (!pane.recoveryEpisodeOpen) {
            pane.recoveryEpisodeSerial =
                std::max(0, pane.recoveryEpisodeSerial) + 1;
            pane.recoveryEpisodeOpen = true;
            pane.recoveryHealthyEvidenceCount = 0;
            changed = true;
        } else if (pane.recoveryHealthyEvidenceCount != 0) {
            pane.recoveryHealthyEvidenceCount = 0;
            changed = true;
        }
        return changed;
    }

    if (!pane.recoveryEpisodeOpen) {
        if (pane.recoveryHealthyEvidenceCount != 0) {
            pane.recoveryHealthyEvidenceCount = 0;
            changed = true;
        }
        return changed;
    }

    if (IsRecoveryHealthyState(pane.state)) {
        ++pane.recoveryHealthyEvidenceCount;
        changed = true;
        if (pane.recoveryHealthyEvidenceCount >= 2) {
            pane.recoveryEpisodeOpen = false;
            pane.recoveryHealthyEvidenceCount = 0;
        }
        return changed;
    }

    // Loading/Unknown/Login/Browser failures are not proof that the
    // previous recovery incident ended. Keep the episode open.
    if (pane.recoveryHealthyEvidenceCount != 0) {
        pane.recoveryHealthyEvidenceCount = 0;
        changed = true;
    }
    return changed;
}

std::wstring RecoveryEpisodeSignature(
    const ProjectPane& pane
) {
    const int serial =
        std::max(1, pane.recoveryEpisodeSerial);
    return
        L"E" + std::to_wstring(serial) +
        L"|G" +
        std::to_wstring(std::max(1, pane.generation)) +
        L"|" + pane.currentUrl;
}

void ResetAutoRecoveryEvidence(ProjectPane& pane) {
    pane.autoRecoveryEvidenceCount = 0;
    pane.autoRecoverySuspectSince = 0;
    pane.autoRecoveryState = BrowserState::Unknown;
}

void MaybeAutoSafeRecovery(ProjectPane& pane) {
    if (!g_autoSafeRecovery ||
        !IsAutoRecoverableState(pane.state)) {
        ResetAutoRecoveryEvidence(pane);
        return;
    }

    if (!pane.webview ||
        !IsConcreteChatUrl(pane.linkedChatUrl) ||
        pane.currentUrl != pane.linkedChatUrl) {
        ResetAutoRecoveryEvidence(pane);
        return;
    }

    if (pane.stopVisible) {
        pane.statusDetail =
            L"정지 버튼 표시 중 · 현재 턴 진행으로 간주 · "
            L"자동 안전복구 보류";
        ResetAutoRecoveryEvidence(pane);
        return;
    }

    const ProjectWorkSnapshot work =
        ReadProjectWorkSnapshot(pane);
    const AutoRecoveryEvidenceState evidence =
        EvaluateAutoRecoveryEvidence(pane, work);
    const bool highConfidenceDeadTurn =
        IsHighConfidenceDeadTurn(pane);

    if (evidence ==
        AutoRecoveryEvidenceState::UncertainTransaction) {
        pane.statusDetail =
            L"불확실한 transaction이 있어 자동 안전복구 금지 · "
            L"UNKNOWN_NO_REPLAY";
        ResetAutoRecoveryEvidence(pane);
        return;
    }

    if (evidence ==
        AutoRecoveryEvidenceState::ActiveBackend &&
        AutoRecoveryEvidenceBlocks(
            evidence,
            highConfidenceDeadTurn
        )) {
        pane.statusDetail =
            L"Chat 이상 감지 · 실제 작업은 진행 중";
        if (work.task.totalSteps > 0) {
            pane.statusDetail +=
                L" " +
                std::to_wstring(work.task.completedSteps) +
                L"/" +
                std::to_wstring(work.task.totalSteps);
        }
        pane.statusDetail +=
            L" · 자동 안전복구 보류";
        ResetAutoRecoveryEvidence(pane);
        return;
    }

    if (evidence ==
        AutoRecoveryEvidenceState::CheckpointInProgress &&
        AutoRecoveryEvidenceBlocks(
            evidence,
            highConfidenceDeadTurn
        )) {
        pane.statusDetail =
            L"checkpoint에 진행 중 기록 있음 · "
            L"자동 안전복구 보류 · 상태 확인 필요";
        ResetAutoRecoveryEvidence(pane);
        return;
    }

    const ULONGLONG now = GetTickCount64();
    const ULONGLONG confirmMs =
        highConfidenceDeadTurn
            ? kHighConfidenceAutoRecoveryConfirmMs
            : kAutoRecoveryConfirmMs;
    if (pane.autoRecoveryState != pane.state) {
        pane.autoRecoveryState = pane.state;
        pane.autoRecoveryEvidenceCount = 1;
        pane.autoRecoverySuspectSince = now;
        pane.statusDetail =
            highConfidenceDeadTurn
                ? L"명시적 stream 오류 + 정지 버튼 없음 · 자동 안전복구 확인 중"
                : L"비정상 상태 확인 중 · 자동 안전복구 대기";
        return;
    }

    ++pane.autoRecoveryEvidenceCount;
    if (pane.autoRecoveryEvidenceCount < 2 ||
        pane.autoRecoverySuspectSince == 0 ||
        now - pane.autoRecoverySuspectSince <
            confirmMs) {
        pane.statusDetail =
            highConfidenceDeadTurn
                ? L"명시적 stream 오류 재확인 중 · 자동 안전복구 대기"
                : L"비정상 상태 재확인 중 · 자동 안전복구 대기";
        return;
    }

    const std::wstring signature =
        RecoveryEpisodeSignature(pane);
    if ((!pane.lastRecoverySignature.empty() &&
         pane.lastRecoverySignature == signature) ||
        (!pane.lastAutoRecoverySignature.empty() &&
         pane.lastAutoRecoverySignature == signature)) {
        pane.statusDetail =
            L"이 상태에는 자동 안전복구를 이미 시도함 · "
            L"NO-REPLAY";
        ResetAutoRecoveryEvidence(pane);
        return;
    }

    pane.lastAutoRecoverySignature = signature;
    pane.statusDetail =
        highConfidenceDeadTurn
            ? L"stream 오류 + 정지 버튼 없음 확인 · 자동 안전복구 1회"
            : L"비정상 정지 확인 · 자동 안전복구 1회";
    SaveProject(pane);
    ResetAutoRecoveryEvidence(pane);
    SendSafeResumeTrusted(
        pane,
        kRecoveryPrompt,
        signature
    );
}

void WriteIncidentPackage(ProjectPane& pane, const std::wstring& status) {
    if (pane.incidentId.empty()) return;
    const std::wstring root = ProjectFolderValue(pane);
    const std::wstring task = ProjectTaskValue(pane);
    const std::wstring bridgeReceipt = LatestBridgeReceipt(pane);
    const std::wstring dsState = DevSpaceDoctorState(pane);
    const std::wstring adState =
        CanConnectLocal(18767) ? L"UP" : L"DOWN";

    const std::wstring content =
        L"schema=1\n"
        L"incident_id=" + pane.incidentId + L"\n"
        L"project_id=" + pane.projectId + L"\n"
        L"project_name=" + pane.projectName + L"\n"
        L"generation=" + std::to_wstring(pane.generation) + L"\n"
        L"tool=" + pane.incidentTool + L"\n"
        L"status=" + status + L"\n"
        L"main_chat=" + pane.recoverySourceUrl + L"\n"
        L"recovery_chat=" + pane.recoveryChatUrl + L"\n"
        L"root=" + root + L"\n"
        L"task=" + task + L"\n"
        L"browser_state=" + std::wstring(StateName(pane.state)) + L"\n"
        L"tool_signal=" + pane.toolSignal + L"\n"
        L"devspace_doctor=" + dsState + L"\n"
        L"agentdock_transport=" + adState + L"\n"
        L"bridge_receipt=" + bridgeReceipt + L"\n"
        L"starter_send_intent=" +
            std::wstring(pane.recoverySendIntentRecorded ? L"1" : L"0") + L"\n"
        L"starter_sent=" +
            std::wstring(pane.recoveryStarterSent ? L"1" : L"0") + L"\n"
        L"starter_receipt=" +
            std::wstring(pane.recoveryReceiptConfirmed ? L"1" : L"0") + L"\n"
        L"verified=" +
            std::wstring(pane.recoveryVerified ? L"1" : L"0") + L"\n"
        L"continue_sent=" +
            std::wstring(pane.recoveryContinueSent ? L"1" : L"0") + L"\n"
        L"no_replay=Recovery Session must not perform project work or replay the original task. Diagnose and repair the named tool only.\n";

    WriteUtf8File(IncidentFile(pane), content);
}

std::wstring BuildRecoveryStarter(const ProjectPane& pane) {
    return
        L"# WEB CODER Temporary Recovery Session\n\n"
        L"이 대화는 프로젝트 '" + pane.projectName +
        L"'의 도구 장애 복구 전용 임시 세션입니다.\n"
        L"authoritative MAIN Chat: " + pane.recoverySourceUrl + L"\n"
        L"Generation: " + std::to_wstring(pane.generation) + L"\n"
        L"incident: " + IncidentFile(pane).wstring() + L"\n"
        L"target tool: " + pane.incidentTool + L"\n"
        L"project root: " + ProjectFolderValue(pane) + L"\n"
        L"Tool Doctor signal: " + pane.toolSignal + L"\n"
        L"DevSpace basic state: " + DevSpaceDoctorState(pane) + L"\n\n"
        L"중요 규칙:\n"
        L"1. 기존 프로젝트 작업을 수행하거나 재실행하지 마세요.\n"
        L"2. 먼저 transport/auth/config/allowed roots/process/log와 실행 중 session을 읽기 전용으로 진단하세요.\n"
        L"3. 실행 중 작업이 있거나 상태가 불명확하면 파괴적 복구를 하지 말고 UNKNOWN_NO_REPLAY로 보고하세요.\n"
        L"4. 원인을 특정한 뒤 필요한 최소 변경만 수행하세요.\n"
        L"5. 복구 후 해당 project root의 실제 도구 동작을 read-only probe로 재검증하세요.\n"
        L"6. 도구 역할을 고정하지 마세요. 가장 적합한 정상 도구를 먼저 쓰고, target tool이 실패/ROOT_BLOCKED/timeout이면 상태를 확인한 뒤 같은 목표를 안전하게 달성할 수 있는 다른 정상 도구로 전환하세요.\n"
        L"7. 이 PC(gram)에서는 DevSpace를 사용하고 DevSpace 2는 다른 컴퓨터용입니다.\n"
        L"8. 변경 사항, 검증 결과, 남은 위험을 명확히 보고하세요.\n";
}

std::wstring RecoveryContinuePrompt(const ProjectPane& pane) {
    return
        pane.incidentTool +
        L" 복구 및 검증이 완료되었습니다. 기존 프로젝트 작업을 재실행하지 말고 "
        L"현재 session/process/artifact/checkpoint 상태를 다시 확인한 뒤, "
        L"실제로 중단된 지점에서만 기존 작업을 이어가 주세요. "
        L"이미 진행 중이거나 완료된 작업은 중복 실행하지 마세요.";
}

void ResetIncident(ProjectPane& pane) {
    pane.incidentActive = false;
    pane.recoveryStarterSent = false;
    pane.recoverySendPending = false;
    pane.recoverySendIntentRecorded = false;
    pane.recoveryReceiptConfirmed = false;
    pane.recoveryUncertain = false;
    pane.recoveryVerified = false;
    pane.recoveryContinueSent = false;
    pane.recoveryContinueSendPending = false;
    pane.recoveryContinueSendIntentRecorded = false;
    pane.recoveryContinueUncertain = false;
    pane.recoverySessionBaselineUsers = -1;
    pane.recoveryContinueBaselineUsers = -1;
    pane.recoverySessionStartedAt = 0;
    pane.recoveryContinueStartedAt = 0;
    pane.incidentId.clear();
    pane.incidentTool.clear();
    pane.incidentStatus.clear();
    pane.recoverySourceUrl.clear();
    pane.recoveryChatUrl.clear();
}

bool PrepareRecoveryIncident(ProjectPane& pane, const std::wstring& tool) {
    if (pane.incidentActive ||
        pane.handoffActive ||
        !pane.webview ||
        !IsConcreteChatUrl(pane.linkedChatUrl) ||
        pane.state == BrowserState::Generating) {
        return false;
    }

    const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();

    pane.incidentActive = true;
    pane.incidentId =
        L"i-" + std::to_wstring(stamp) +
        L"-g" + std::to_wstring(pane.generation);
    pane.incidentTool = tool;
    pane.incidentStatus = L"PREPARED";
    pane.recoverySourceUrl = pane.linkedChatUrl;
    pane.recoveryChatUrl.clear();
    pane.recoveryStarterSent = false;
    pane.recoverySendPending = false;
    pane.recoverySendIntentRecorded = false;
    pane.recoveryReceiptConfirmed = false;
    pane.recoveryUncertain = false;
    pane.recoveryVerified = false;
    pane.recoveryContinueSent = false;
    pane.recoverySessionBaselineUsers = -1;
    pane.recoveryContinueBaselineUsers = -1;
    pane.recoverySessionStartedAt = 0;
    pane.recoveryContinueStartedAt = 0;

    WriteIncidentPackage(pane, L"PREPARED");
    SaveProject(pane);
    return true;
}

void CloseIncident(
    ProjectPane& pane,
    const std::wstring& finalStatus,
    bool returnToMain
) {
    if (!pane.incidentActive) return;
    WriteIncidentPackage(pane, finalStatus);
    const std::wstring mainUrl = pane.recoverySourceUrl;
    ResetIncident(pane);
    pane.statusDetail =
        finalStatus == L"COMPLETED"
            ? L"도구 복구 반영 완료"
            : L"Recovery 종료 · MAIN 유지";
    SaveProject(pane);

    if (returnToMain &&
        pane.webview &&
        IsConcreteChatUrl(mainUrl)) {
        pane.currentUrl = mainUrl;
        pane.webview->Navigate(mainUrl.c_str());
    }
}

std::filesystem::path HandoffFile(const ProjectPane& pane) {
    if (pane.handoffId.empty()) return {};
    return HandoffProjectDir(pane) / (pane.handoffId + L".txt");
}

void WriteHandoffPackage(ProjectPane& pane, const std::wstring& status) {
    if (pane.handoffId.empty()) return;
    const std::wstring root = ProjectFolderValue(pane);
    const std::wstring task = ProjectTaskValue(pane);
    const std::wstring receipt = LatestBridgeReceipt(pane);
    const std::wstring ad = CanConnectLocal(18767) ? L"UP" : L"DOWN";
    const std::wstring ds = CanConnectLocal(7676) ? L"UP" : L"DOWN";
    const std::wstring content =
        L"schema=1\n"
        L"handoff_id=" + pane.handoffId + L"\n"
        L"project_id=" + pane.projectId + L"\n"
        L"project_name=" + pane.projectName + L"\n"
        L"generation_from=" + std::to_wstring(pane.generation) + L"\n"
        L"generation_to=" + std::to_wstring(pane.generation + 1) + L"\n"
        L"status=" + status + L"\n"
        L"source_chat=" + pane.handoffSourceUrl + L"\n"
        L"candidate_chat=" + pane.handoffCandidateUrl + L"\n"
        L"root=" + root + L"\n"
        L"task=" + task + L"\n"
        L"browser_state=" + std::wstring(StateName(pane.state)) + L"\n"
        L"bridge_receipt=" + receipt + L"\n"
        L"agentdock_endpoint=" + ad + L"\n"
        L"devspace_endpoint=" + ds + L"\n"
        L"desktop_commander=EXTERNAL_RECOVERY_CHANNEL\n"
        L"starter_send_intent_recorded=" + std::wstring(pane.handoffSendIntentRecorded ? L"1" : L"0") + L"\n"
        L"starter_auto_attempted=" + std::wstring(pane.handoffAutoStarterAttempted ? L"1" : L"0") + L"\n"
        L"starter_sent=" + std::wstring(pane.handoffStarterSent ? L"1" : L"0") + L"\n"
        L"starter_receipt_confirmed=" + std::wstring(pane.handoffReceiptConfirmed ? L"1" : L"0") + L"\n"
        L"starter_baseline_users=" + std::to_wstring(pane.handoffBaselineUsers) + L"\n"
        L"starter_baseline_turns=" + std::to_wstring(pane.handoffBaselineTurns) + L"\n"
        L"starter_marker_visible=" + std::wstring(pane.handoffStarterMarkerVisible ? L"1" : L"0") + L"\n"
        L"no_replay=Do not repeat completed, running, or uncertain work. Check session/process/artifact/tool state first.\n";
    WriteUtf8File(HandoffFile(pane), content);
}

std::wstring BuildHandoffStarter(const ProjectPane& pane) {
    const std::wstring package = HandoffFile(pane).wstring();
    const std::wstring root = ProjectFolderValue(pane);
    const std::wstring task = ProjectTaskValue(pane);
    const std::wstring receipt = LatestBridgeReceipt(pane);
    const std::wstring ad = CanConnectLocal(18767) ? L"UP" : L"DOWN";
    const std::wstring ds = CanConnectLocal(7676) ? L"UP" : L"DOWN";
    return
        L"# WEB CODER 안전 인계\n\n"
        L"이 대화는 프로젝트 '" + pane.projectName + L"'의 Generation " +
        std::to_wstring(pane.generation + 1) + L" candidate입니다.\n"
        L"이전 Generation " + std::to_wstring(pane.generation) +
        L" Chat: " + pane.handoffSourceUrl + L"\n"
        L"로컬 handoff package: " + package + L"\n\n"
        L"[봉인 시점 최소 상태]\n"
        L"- handoff_id: " + pane.handoffId + L"\n"
        L"- project_id: " + pane.projectId + L"\n"
        L"- project root: " + root + L"\n"
        L"- 작업 메모: " + task + L"\n"
        L"- 이전 browser state: " + std::wstring(StateName(pane.state)) + L"\n"
        L"- latest Bridge receipt: " + receipt + L"\n"
        L"- AgentDock endpoint: " + ad + L"\n"
        L"- DevSpace endpoint: " + ds + L"\n"
        L"- machine routing: " + std::wstring(kMachineToolRoutingRule) + L"\n"
        L"- Desktop Commander: external recovery channel\n\n"
        L"중요: 기존 작업을 재실행하지 마세요. 먼저 실제 session/process/artifact/tool 상태와 위 handoff package를 확인하세요. "
        L"진행 중이면 중복 실행하지 말고 기다리거나 상태를 보고하고, 완료됐으면 결과만 회수해 보고하며, "
        L"실제로 중단된 경우에만 이어서 진행하세요. 불확실하면 UNKNOWN_NO_REPLAY로 보고하고 멈추세요.";
}

void ResetHandoff(ProjectPane& pane) {
    pane.handoffActive = false;
    pane.handoffStarterSent = false;
    pane.handoffSendPending = false;
    pane.handoffSendIntentRecorded = false;
    pane.handoffAutoStarterAttempted = false;
    pane.handoffReceiptConfirmed = false;
    pane.handoffUncertain = false;
    pane.handoffBaselineUsers = -1;
    pane.handoffBaselineTurns = -1;
    pane.handoffStarterMarkerVisible = false;
    pane.handoffStartedAt = 0;
    pane.handoffId.clear();
    pane.handoffSourceUrl.clear();
    pane.handoffCandidateUrl.clear();
    pane.handoffStatus.clear();
}

bool PrepareHandoff(ProjectPane& pane) {
    if (!IsConcreteChatUrl(pane.linkedChatUrl) || !pane.webview) return false;
    if (pane.handoffActive || pane.incidentActive || pane.recoveryPending || pane.nextActionPending) return false;
    if (pane.state == BrowserState::Generating) return false;

    const auto stamp = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
    pane.handoffActive = true;
    pane.newChatArmed = false;
    pane.handoffId =
        L"h-" + std::to_wstring(stamp) +
        L"-g" + std::to_wstring(pane.generation) +
        L"-to-g" + std::to_wstring(pane.generation + 1);
    pane.handoffSourceUrl = pane.linkedChatUrl;
    pane.handoffCandidateUrl.clear();
    pane.handoffStarterSent = false;
    pane.handoffSendIntentRecorded = false;
    pane.handoffAutoStarterAttempted = false;
    pane.handoffReceiptConfirmed = false;
    pane.handoffUncertain = false;
    pane.handoffBaselineUsers = -1;
    pane.handoffBaselineTurns = -1;
    pane.handoffStarterMarkerVisible = false;
    pane.handoffStartedAt = 0;
    pane.handoffStatus = L"새 Chat 준비";
    WriteHandoffPackage(pane, L"PREPARED");
    SaveProject(pane);
    return true;
}

bool CanCommitHandoff(const ProjectPane& pane) {
    return
        pane.handoffActive &&
        !pane.handoffUncertain &&
        pane.handoffSendIntentRecorded &&
        pane.handoffStarterSent &&
        pane.handoffReceiptConfirmed &&
        pane.handoffCandidateUrl != pane.handoffSourceUrl &&
        pane.handoffCandidateUrl != pane.linkedChatUrl &&
        pane.currentUrl == pane.handoffCandidateUrl &&
        IsConcreteChatUrl(pane.handoffCandidateUrl) &&
        !IsLocalChatgptConversationUrl(
            pane.handoffCandidateUrl
        );
}

BrowserState NormalizeObservedStateForGeneration(
    const ProjectPane& pane,
    const std::wstring& observedUrl,
    BrowserState observedState
) {
    if (pane.conversationLimitReached &&
        !pane.linkedChatUrl.empty() &&
        observedUrl == pane.linkedChatUrl) {
        return BrowserState::ConversationLimit;
    }
    return observedState;
}

void ResetGenerationSessionState(ProjectPane& pane) {
    pane.conversationLimitReached = false;
    pane.sessionAnomalyCount = 0;
    pane.conversationTextChars = 0;
    pane.conversationTurnCount = 0;
    pane.recoveryEpisodeSerial = 0;
    pane.recoveryEpisodeOpen = false;
    pane.recoveryHealthyEvidenceCount = 0;
    pane.lastRecoverySignature.clear();
    pane.lastAutoRecoverySignature.clear();
    ResetAutoRecoveryEvidence(pane);
}

bool CommitHandoff(ProjectPane& pane) {
    if (!CanCommitHandoff(pane)) {
        if (IsLocalChatgptConversationUrl(
                pane.handoffCandidateUrl
            )) {
            pane.handoffStatus =
                L"canonical Chat URL 대기";
            pane.statusDetail =
                L"인계 receipt 확인 · canonical MAIN 대기";
            SaveProject(pane);
        }
        return false;
    }
    WriteHandoffPackage(pane, L"COMMITTED");
    pane.linkedChatUrl = pane.handoffCandidateUrl;
    ArmCanonicalHandoffAlias(pane);
    pane.generation = std::max(1, pane.generation + 1);
    ResetGenerationSessionState(pane);
    pane.newChatArmed = false;
    ResetHandoff(pane);
    pane.statusDetail = L"세션 인계 완료";
    SaveProject(pane);
    return true;
}

void CancelHandoff(ProjectPane& pane) {
    if (!pane.handoffActive) return;
    WriteHandoffPackage(
        pane,
        pane.handoffUncertain ? L"CANCELLED_UNKNOWN_NO_REPLAY" : L"CANCELLED"
    );
    const std::wstring source = pane.handoffSourceUrl;
    ResetHandoff(pane);
    pane.statusDetail = L"인계 취소 · 기존 Gen 유지";
    SaveProject(pane);
    if (pane.webview && IsConcreteChatUrl(source)) {
        pane.currentUrl = source;
        pane.webview->Navigate(source.c_str());
    }
}

void RememberConversation(ProjectPane& pane, const std::wstring& url) {
    if (TryPromoteCanonicalHandoffMainFromNavigation(
            pane,
            url
        )) {
        SaveProject(pane);
        return;
    }

    pane.currentUrl = url;

    if (NextActionNeedsMainReturn(pane)) {
        FinishNextActionNotSent(
            pane,
            L"MAIN_CHAT_NAVIGATION_ABORTED"
        );
        return;
    }

    if (!IsConcreteChatUrl(url)) return;

    if (pane.incidentActive) {
        if (url == pane.recoverySourceUrl) return;
        if (pane.recoveryChatUrl.empty()) {
            pane.recoveryChatUrl = url;
            pane.incidentStatus = L"RECOVERY_CHAT_OBSERVED";
            WriteIncidentPackage(pane, L"RECOVERY_CHAT_OBSERVED");
            SaveProject(pane);
        } else if (url != pane.recoveryChatUrl) {
            pane.statusDetail =
                L"다른 Chat 관측 · Recovery 연결 유지";
        }
        return;
    }

    if (pane.handoffActive) {
        if (url == pane.handoffSourceUrl) return;
        if (pane.handoffCandidateUrl != url) {
            pane.handoffCandidateUrl = url;
            pane.handoffStatus = L"candidate 관측";
            WriteHandoffPackage(pane, L"CANDIDATE_OBSERVED");
            SaveProject(pane);
        }
        return;
    }

    if (pane.linkedChatUrl == url) return;

    if (pane.linkedChatUrl.empty() || pane.newChatArmed) {
        const bool freshManualChat = pane.newChatArmed;
        pane.linkedChatUrl = url;
        ArmCanonicalHandoffAlias(pane);
        pane.newChatArmed = false;
        if (freshManualChat) {
            ResetGenerationSessionState(pane);
        }
        if (pane.chatOpenButton) EnableWindow(pane.chatOpenButton, TRUE);
        SaveProject(pane);
        pane.statusDetail = L"Chat 연결 갱신";
        return;
    }

    pane.statusDetail = L"다른 Chat 관측 · 프로젝트 연결 유지";
}

bool CanSafeResumeNow(const ProjectPane& pane) {
    return
        !pane.handoffActive &&
        !pane.incidentActive &&
        pane.state != BrowserState::ConversationLimit &&
        (pane.state == BrowserState::TurnTimeout ||
         pane.state == BrowserState::StalledSuspected ||
         pane.state == BrowserState::StreamError ||
         pane.nextActionUncertain) &&
        pane.webview != nullptr &&
        !pane.recoveryPending;
}

struct ProjectUiFacts {
    bool safeResumeAllowed = false;
    bool linkedChatConcrete = false;
    bool webviewReady = false;
    bool currentIsMain = false;
    bool backendWorkActive = false;
    bool nextPlanOk = false;
    bool nextPlanFresh = false;
    HandoffRecommendation handoffLevel =
        HandoffRecommendation::None;
};

struct ProjectUiPolicy {
    bool safeResumeEnabled = false;
    bool chatOpenEnabled = false;
    bool handoffEnabled = false;
    std::wstring handoffText = L"세션 인계";
    bool toolRecoveryEnabled = false;
    std::wstring toolRecoveryText = L"도구 복구";
    bool nextActionEnabled = false;
    std::wstring nextActionText = L"다음 작업";
};

ProjectUiFacts BuildProjectUiFacts(
    const ProjectPane& pane,
    const ProjectWorkSnapshot& work,
    const NextActionPlan& plan
) {
    ProjectUiFacts facts;
    facts.safeResumeAllowed = CanSafeResumeNow(pane);
    facts.linkedChatConcrete =
        IsConcreteChatUrl(pane.linkedChatUrl);
    facts.webviewReady = pane.webview != nullptr;
    facts.currentIsMain =
        facts.linkedChatConcrete &&
        pane.currentUrl == pane.linkedChatUrl;
    facts.backendWorkActive =
        work.task.found && work.task.active;
    facts.nextPlanOk = plan.ok;
    facts.handoffLevel =
        GetHandoffRecommendation(pane);

    if (plan.ok) {
        const std::wstring signature =
            NextActionSignature(pane, plan);
        facts.nextPlanFresh =
            (pane.lastNextActionKey.empty() ||
             pane.lastNextActionKey != plan.action) &&
            (pane.lastNextActionSignature.empty() ||
             signature != pane.lastNextActionSignature);
    }

    return facts;
}

ProjectUiPolicy DeriveProjectUiPolicy(
    const ProjectPane& pane,
    const ProjectUiFacts& facts
) {
    ProjectUiPolicy ui;
    ui.safeResumeEnabled =
        facts.safeResumeAllowed;
    ui.chatOpenEnabled =
        facts.linkedChatConcrete;

    ui.handoffText =
        pane.state == BrowserState::ConversationLimit
            ? L"세션 인계 필요"
            : facts.handoffLevel ==
                    HandoffRecommendation::Strong
                ? L"인계 강력 권장"
                : facts.handoffLevel ==
                        HandoffRecommendation::Recommend
                    ? L"세션 인계 권장"
                    : L"세션 인계";

    if (!pane.handoffActive) {
        ui.handoffEnabled =
            !pane.incidentActive &&
            facts.linkedChatConcrete &&
            facts.webviewReady &&
            pane.state != BrowserState::Generating &&
            pane.state != BrowserState::LoginRequired &&
            pane.state != BrowserState::BrowserFailed &&
            pane.state != BrowserState::Unknown;
        if (pane.state == BrowserState::Generating &&
            facts.handoffLevel !=
                HandoffRecommendation::None) {
            ui.handoffText =
                facts.handoffLevel ==
                    HandoffRecommendation::Strong
                    ? L"응답 후 인계 강력 권장"
                    : L"응답 후 인계 권장";
        }
    } else if (pane.handoffUncertain) {
        ui.handoffText = L"인계 취소";
        ui.handoffEnabled = true;
    } else if (pane.handoffSendPending) {
        ui.handoffText = L"Starter 전송 중";
    } else if (!pane.handoffStarterSent) {
        if (pane.currentUrl == pane.handoffSourceUrl) {
            ui.handoffText = L"인계 계속/취소";
            ui.handoffEnabled = true;
        } else if (
            pane.state == BrowserState::Ready ||
            pane.state == BrowserState::Complete
        ) {
            ui.handoffText =
                pane.handoffAutoStarterAttempted
                    ? L"Starter 재시도"
                    : L"Starter 전송";
            ui.handoffEnabled = true;
        } else {
            ui.handoffText = L"새 Chat 준비";
        }
    } else {
        ui.handoffText = L"인계 확인 중";
    }

    if (!pane.incidentActive) {
        ui.toolRecoveryEnabled =
            !pane.handoffActive &&
            facts.webviewReady &&
            facts.linkedChatConcrete &&
            pane.state != BrowserState::Generating &&
            pane.state != BrowserState::LoginRequired &&
            pane.state != BrowserState::BrowserFailed &&
            pane.state != BrowserState::Unknown;
    } else if (
        pane.recoveryUncertain ||
        pane.recoveryContinueUncertain
    ) {
        ui.toolRecoveryText = L"복구 중단";
        ui.toolRecoveryEnabled = true;
    } else if (pane.recoveryChatUrl.empty()) {
        ui.toolRecoveryText = L"복구 Chat 준비";
        ui.toolRecoveryEnabled = true;
    } else if (!pane.recoveryStarterSent) {
        if (pane.currentUrl == pane.recoveryChatUrl &&
            (pane.state == BrowserState::Ready ||
             pane.state == BrowserState::Complete)) {
            ui.toolRecoveryText = L"Recovery Starter";
        } else {
            ui.toolRecoveryText = L"Recovery 열기";
        }
        ui.toolRecoveryEnabled = true;
    } else if (!pane.recoveryReceiptConfirmed) {
        ui.toolRecoveryText = L"Starter 확인 중";
    } else if (!pane.recoveryVerified) {
        ui.toolRecoveryText =
            pane.currentUrl == pane.recoveryChatUrl
                ? L"복구 확인"
                : L"Recovery 열기";
        ui.toolRecoveryEnabled = true;
    } else if (!pane.recoveryContinueSent) {
        ui.toolRecoveryText =
            facts.currentIsMain
                ? L"복구 반영 계속"
                : L"MAIN 복귀";
        ui.toolRecoveryEnabled = true;
    } else {
        ui.toolRecoveryText = L"반영 확인 중";
    }

    if (pane.nextActionUncertain ||
        pane.nextActionSendIntentRecorded) {
        ui.nextActionText =
            facts.nextPlanOk
                ? L"다음 작업 있음 · 전송 보류"
                : L"다음 작업 불명";
    } else if (pane.nextActionPending) {
        ui.nextActionText = L"다음 작업 확인 중";
    } else {
        const bool canReturnToMain =
            !pane.handoffActive &&
            !pane.incidentActive &&
            !pane.recoveryPending &&
            facts.webviewReady &&
            facts.linkedChatConcrete &&
            !facts.currentIsMain;

        if (canReturnToMain) {
            ui.nextActionText = L"MAIN 복귀";
            ui.nextActionEnabled = true;
        } else {
            ui.nextActionEnabled =
                facts.nextPlanOk &&
                facts.nextPlanFresh &&
                !facts.backendWorkActive &&
                !pane.handoffActive &&
                !pane.incidentActive &&
                !pane.recoveryPending &&
                facts.webviewReady &&
                facts.currentIsMain &&
                (pane.state == BrowserState::Ready ||
                 pane.state == BrowserState::Complete);
        }
    }

    return ui;
}

bool ReconcileProjectDurableState(
    ProjectPane& pane
) {
    const bool changed =
        ReconcileConfirmedNextActionStart(pane) ||
        ReconcileResolvedNextAction(pane);
    if (changed) {
        SaveProject(pane);
    }
    return changed;
}

void SetBrowserStatus(ProjectPane& pane) {
    const ProjectWorkSnapshot work =
        ReadProjectWorkSnapshot(pane);
    const std::wstring label =
        BuildUserFacingSummary(pane, work);
    SetWindowTextW(pane.browserStatus, label.c_str());

    const NextActionPlan plan =
        ResolveNextAction(pane);
    const ProjectUiFacts facts =
        BuildProjectUiFacts(pane, work, plan);
    const ProjectUiPolicy ui =
        DeriveProjectUiPolicy(pane, facts);

    EnableWindow(
        pane.safeResumeButton,
        ui.safeResumeEnabled ? TRUE : FALSE
    );

    if (pane.chatOpenButton) {
        EnableWindow(
            pane.chatOpenButton,
            ui.chatOpenEnabled ? TRUE : FALSE
        );
    }

    if (pane.handoffButton) {
        SetWindowTextW(
            pane.handoffButton,
            ui.handoffText.c_str()
        );
        EnableWindow(
            pane.handoffButton,
            ui.handoffEnabled ? TRUE : FALSE
        );
    }

    if (pane.toolRecoveryButton) {
        SetWindowTextW(
            pane.toolRecoveryButton,
            ui.toolRecoveryText.c_str()
        );
        EnableWindow(
            pane.toolRecoveryButton,
            ui.toolRecoveryEnabled ? TRUE : FALSE
        );
    }

    if (pane.nextActionButton) {
        SetWindowTextW(
            pane.nextActionButton,
            ui.nextActionText.c_str()
        );
        EnableWindow(
            pane.nextActionButton,
            ui.nextActionEnabled ? TRUE : FALSE
        );
    }
}

bool HasHandoffReceiptEvidence(const ProjectPane& pane) {
    if (!pane.handoffActive ||
        !pane.handoffStarterSent ||
        !IsConcreteChatUrl(pane.handoffCandidateUrl) ||
        pane.currentUrl != pane.handoffCandidateUrl) {
        return false;
    }
    const bool userCountReceipt =
        pane.handoffBaselineUsers >= 0 &&
        pane.userCount > pane.handoffBaselineUsers;
    const bool turnCountReceipt =
        pane.handoffBaselineTurns >= 0 &&
        pane.conversationTurnCount > pane.handoffBaselineTurns;
    return
        userCountReceipt ||
        turnCountReceipt ||
        pane.handoffStarterMarkerVisible;
}

bool ShouldAutoSendHandoffStarter(const ProjectPane& pane) {
    return
        pane.handoffActive &&
        !pane.handoffStarterSent &&
        !pane.handoffSendPending &&
        !pane.handoffSendIntentRecorded &&
        !pane.handoffAutoStarterAttempted &&
        !pane.handoffUncertain &&
        pane.currentUrl != pane.handoffSourceUrl &&
        (pane.state == BrowserState::Ready ||
         pane.state == BrowserState::Complete);
}

void SendHandoffStarter(ProjectPane& pane);

void OnInspectResult(int index, HRESULT errorCode, LPCWSTR resultObjectAsJson) {
    auto& pane = g_projects[index];
    pane.inspectPending = false;
    if (FAILED(errorCode) || !resultObjectAsJson) {
        pane.statusDetail = L"DOM 관측 실패";
        SetBrowserStatus(pane);
        return;
    }

    std::wstring payload = JsonStringPayload(resultObjectAsJson);
    auto parts = Split(payload, L'|');
    if (parts.size() < 6) {
        pane.statusDetail = L"관측값 해석 실패";
        SetBrowserStatus(pane);
        return;
    }

    const ULONGLONG now = GetTickCount64();
    pane.previousState = pane.state;
    const BrowserState rawObservedState =
        ParseState(parts[0]);
    pane.userCount = ToInt(parts[1]);
    pane.assistantCount = ToInt(parts[2]);
    const std::wstring observedUrl = UrlDecode(parts[3]);
    const BrowserState observedState =
        NormalizeObservedStateForGeneration(
            pane,
            observedUrl,
            rawObservedState
        );
    const std::wstring fingerprint = parts[4];
    pane.toolSignal = parts[5];
    pane.conversationTextChars =
        parts.size() >= 7 ? std::max(0, ToInt(parts[6])) : 0;
    pane.conversationTurnCount =
        parts.size() >= 8 ? std::max(0, ToInt(parts[7])) :
        std::max(0, pane.userCount) +
        std::max(0, pane.assistantCount);
    pane.stopVisible =
        parts.size() >= 9 && parts[8] == L"1";
    pane.handoffStarterMarkerVisible =
        parts.size() >= 10 && parts[9] == L"1";
    const int handoffCandidateGeneration =
        parts.size() >= 11 ? ToInt(parts[10]) : 0;
    const std::wstring handoffCandidateProject =
        parts.size() >= 12 ? UrlDecode(parts[11]) :
        std::wstring{};
    pane.lastObservedAt = now;
    pane.browserProcessFailed = false;

    if (!observedUrl.empty()) {
        const bool promotedCanonicalMain =
            TryPromoteCanonicalHandoffMain(
                pane,
                observedUrl,
                pane.handoffStarterMarkerVisible,
                handoffCandidateGeneration,
                handoffCandidateProject
            );
        RememberConversation(pane, observedUrl);
        if (promotedCanonicalMain) {
            SaveProject(pane);
        }
    }

    if (observedState == BrowserState::Generating) {
        const ProjectWorkSnapshot observedWork =
            ReadProjectWorkSnapshot(pane);
        const bool backendActive =
            HasActiveBackendEvidence(
                pane,
                observedWork
            );
        const bool enteredGenerating =
            pane.previousState != BrowserState::Generating &&
            pane.previousState != BrowserState::StalledSuspected;
        if (enteredGenerating ||
            pane.lastAssistantChangeAt == 0 ||
            fingerprint != pane.lastAssistantFingerprint) {
            pane.lastAssistantChangeAt = now;
        }
        pane.lastAssistantFingerprint = fingerprint;

        if (now - pane.lastAssistantChangeAt >= kStallSuspectMs &&
            !backendActive) {
            pane.state = BrowserState::StalledSuspected;
            pane.statusDetail = L"응답 변화 120초 없음";
        } else {
            pane.state = BrowserState::Generating;
            if (!pane.recoveryPending) {
                pane.statusDetail =
                    backendActive &&
                    now - pane.lastAssistantChangeAt >=
                        kStallSuspectMs
                        ? L"도구/체크포인트 작업 진행 확인"
                        : L"";
            }
        }
    } else {
        pane.state = observedState;
        pane.lastAssistantFingerprint = fingerprint;
        pane.lastAssistantChangeAt = now;

        if (observedState == BrowserState::StreamError) {
            pane.statusDetail =
                L"응답 stream 오류 감지 · 재실행 금지";
            if (!pane.utilitiesVisible) {
                pane.utilitiesVisible = true;
                HWND moreButton = GetDlgItem(
                    pane.panel,
                    ProjectBase(pane.index) + PC_MORE
                );
                if (moreButton) {
                    SetWindowTextW(moreButton, L"▲");
                }
                LayoutMain();
            }
        } else if (!pane.recoveryPending) {
            pane.statusDetail.clear();
        }
    }

    if (IsSessionAnomalyState(pane.state) &&
        pane.state != pane.previousState) {
        ++pane.sessionAnomalyCount;
        SaveProject(pane);
    }

    if (AdvanceRecoveryEpisodeLifecycle(pane)) {
        SaveProject(pane);
    }

    if (pane.state == BrowserState::ConversationLimit) {
        HandleConversationLimit(pane);
    }

    ReconcileProjectDurableState(pane);
    RefreshUserFacingTaskMemo(pane);

    bool committedHandoff = false;

    if (ShouldAutoSendHandoffStarter(pane)) {
        pane.handoffAutoStarterAttempted = true;
        pane.handoffStatus = L"STARTER_AUTO_ATTEMPT_ARMED";
        pane.statusDetail = L"새 Chat 준비 완료 · starter 자동 전송";
        SaveProject(pane);
        SetBrowserStatus(pane);
        SendHandoffStarter(pane);
    }

    if (pane.recoveryPending) {
        if (pane.safeResumeEnterDispatched &&
            pane.currentUrl == pane.safeResumeTargetUrl &&
            pane.userCount > pane.recoveryBaselineUsers) {
            pane.recoveryPending = false;
            pane.statusDetail = L"안전 재개문 전송 확인";
            SaveProject(pane);
        } else if (GetTickCount64() - pane.recoveryStartedAt > kRecoveryReceiptTimeoutMs) {
            pane.recoveryPending = false;
            pane.statusDetail = L"전송 결과 불명 · NO-REPLAY";
            SaveProject(pane);
        }
    }

    if (pane.handoffActive && pane.handoffStarterSent) {
        const bool strongReceiptEvidence =
            HasHandoffReceiptEvidence(pane);
        if (!pane.handoffReceiptConfirmed &&
            strongReceiptEvidence) {
            pane.handoffReceiptConfirmed = true;
            pane.handoffUncertain = false;
            pane.handoffStatus = L"starter receipt 확인";
            WriteHandoffPackage(pane, L"STARTER_RECEIPT_CONFIRMED");
            SaveProject(pane);
        } else if (!pane.handoffReceiptConfirmed &&
                   !pane.handoffUncertain &&
                   pane.handoffStartedAt > 0 &&
                   now - pane.handoffStartedAt > kRecoveryReceiptTimeoutMs) {
            pane.handoffUncertain = true;
            pane.handoffStatus = L"UNKNOWN_NO_REPLAY";
            WriteHandoffPackage(pane, L"STARTER_SUBMISSION_UNCONFIRMED");
            SaveProject(pane);
        }

        if (pane.handoffReceiptConfirmed &&
            IsConcreteChatUrl(pane.handoffCandidateUrl)) {
            committedHandoff = CommitHandoff(pane);
        }
    }

    bool completedIncident = false;

    if (pane.incidentActive && pane.recoveryStarterSent) {
        if (!pane.recoveryReceiptConfirmed &&
            pane.currentUrl == pane.recoveryChatUrl &&
            pane.userCount > pane.recoverySessionBaselineUsers) {
            pane.recoveryReceiptConfirmed = true;
            pane.incidentStatus = L"RECOVERY_ACTIVE";
            WriteIncidentPackage(pane, L"STARTER_RECEIPT_CONFIRMED");
            SaveProject(pane);
        } else if (!pane.recoveryReceiptConfirmed &&
                   !pane.recoveryUncertain &&
                   pane.recoverySessionStartedAt > 0 &&
                   now - pane.recoverySessionStartedAt >
                       kRecoveryReceiptTimeoutMs) {
            pane.recoveryUncertain = true;
            pane.incidentStatus = L"UNKNOWN_NO_REPLAY";
            WriteIncidentPackage(
                pane,
                L"STARTER_SUBMISSION_UNCONFIRMED"
            );
            SaveProject(pane);
        }
    }

    if (pane.incidentActive && pane.recoveryContinueSent) {
        if (pane.currentUrl == pane.linkedChatUrl &&
            pane.userCount > pane.recoveryContinueBaselineUsers) {
            pane.incidentStatus = L"COMPLETED";
            WriteIncidentPackage(pane, L"CONTINUE_RECEIPT_CONFIRMED");
            CloseIncident(pane, L"COMPLETED", false);
            completedIncident = true;
        } else if (!pane.recoveryContinueUncertain &&
                   pane.recoveryContinueStartedAt > 0 &&
                   now - pane.recoveryContinueStartedAt >
                       kRecoveryReceiptTimeoutMs) {
            pane.recoveryContinueUncertain = true;
            pane.incidentStatus = L"CONTINUE_UNKNOWN_NO_REPLAY";
            WriteIncidentPackage(
                pane,
                L"CONTINUE_SUBMISSION_UNCONFIRMED"
            );
            SaveProject(pane);
        }
    }

    bool confirmedNextAction = false;

    if (pane.nextActionPending) {
        if (pane.nextActionEnterDispatched && pane.nextActionSendIntentRecorded &&
            pane.currentUrl == pane.linkedChatUrl &&
            pane.userCount > pane.nextActionBaselineUsers) {
            KillTimer(
                g_main,
                kNextActionSendTimerBase +
                    static_cast<UINT_PTR>(pane.index)
            );
            pane.nextActionPending = false;
            pane.nextActionSendIntentRecorded = false;
            pane.nextActionUncertain = false;
            pane.nextActionAwaitingSendButton = false;
            pane.nextActionSendButtonAttempts = 0;
            pane.lastNextActionSignature =
                pane.pendingNextActionSignature;
            pane.pendingNextActionSignature.clear();
            pane.lastNextActionKey = pane.pendingNextActionKey;
            pane.pendingNextActionKey.clear();
            pane.nextActionStartedAt = 0;
            pane.nextActionStatus = L"RECEIPT_CONFIRMED";
            pane.statusDetail = L"다음 작업 전송 확인";
            confirmedNextAction = true;
            SaveProject(pane);
        } else if (
            pane.nextActionStartedAt > 0 &&
            now - pane.nextActionStartedAt >
                kRecoveryReceiptTimeoutMs
        ) {
            KillTimer(
                g_main,
                kNextActionSendTimerBase +
                    static_cast<UINT_PTR>(pane.index)
            );
            pane.nextActionPending = false;
            pane.nextActionUncertain = true;
            pane.nextActionAwaitingSendButton = false;
            pane.nextActionSendButtonAttempts = 0;
            pane.lastNextActionSignature =
                pane.pendingNextActionSignature;
            pane.nextActionStatus = L"UNKNOWN_NO_REPLAY";
            pane.statusDetail =
                L"다음 작업 전송 결과 불명 · NO-REPLAY";
            SaveProject(pane);
        }
    }

    // Existing UNKNOWN_NO_REPLAY requires external state/receipt reconciliation.
    // A later user-count increase is not permission to release an uncertain intent.

    MaybeAutoSafeRecovery(pane);

    if (!committedHandoff &&
        !completedIncident &&
        !confirmedNextAction &&
        !pane.recoveryPending &&
        !pane.handoffActive &&
        !pane.incidentActive &&
        !pane.nextActionPending &&
        !pane.nextActionUncertain &&
        !IsAutoRecoverableState(pane.state)) {
        pane.statusDetail.clear();
    }

    SetBrowserStatus(pane);
}

void InspectProject(ProjectPane& pane) {
    if (!pane.webview || pane.browserProcessFailed || pane.inspectPending || !pane.monitoring) return;
    pane.inspectPending = true;
    std::wstring script = InspectScript();
    int index = pane.index;
    pane.webview->ExecuteScript(
        script.c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [index](HRESULT errorCode, LPCWSTR resultObjectAsJson) -> HRESULT {
                OnInspectResult(index, errorCode, resultObjectAsJson);
                return S_OK;
            }).Get()
    );
}

void NavigateProject(ProjectPane& pane, const std::wstring& url) {
    if (!pane.webview) {
        MessageBoxW(g_main, L"임베디드 브라우저가 아직 준비되지 않았습니다.", kAppTitle, MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::wstring target = url;
    if (target.empty()) target = L"https://chatgpt.com/";
    if (target.find(L"://") == std::wstring::npos) target = L"https://" + target;
    pane.currentUrl = target;
    pane.webview->Navigate(target.c_str());
}

const wchar_t kRecoveredSafeFocusTail[] = LR"RECOVERED_JS(;
const visible = (el) => {
  if (!el) return false;
  const s = getComputedStyle(el);
  return s.display !== 'none' &&
    s.visibility !== 'hidden' &&
    el.getClientRects().length > 0;
};
const norm = (v) =>
  String(v || '').replace(/\s+/gu, ' ').trim();

const composer = [...document.querySelectorAll(
  '#prompt-textarea,[data-testid="composer-text-input"],[contenteditable="true"][role="textbox"],.ProseMirror[contenteditable="true"],textarea'
)].find((el) => visible(el) && !el.closest('[aria-hidden="true"]'));

if (!composer) return 'NO_COMPOSER';

const current =
  composer.tagName === 'TEXTAREA' ||
  composer.tagName === 'INPUT'
    ? composer.value
    : (composer.innerText || composer.textContent || '');

if (norm(current) &&
    norm(current) !== norm(expected)) {
  return 'DRAFT_CONFLICT';
}

composer.focus();

if (composer.tagName === 'TEXTAREA' ||
    composer.tagName === 'INPUT') {
  composer.select();
} else {
  const range = document.createRange();
  range.selectNodeContents(composer);
  const selection = window.getSelection();
  selection.removeAllRanges();
  selection.addRange(range);
}

return 'COMPOSER_READY';
})())RECOVERED_JS";
const wchar_t kRecoveredSafeVerifyTail[] = LR"RECOVERED_JS(;
const visible = (el) => {
  if (!el) return false;
  const s = getComputedStyle(el);
  return s.display !== 'none' &&
    s.visibility !== 'hidden' &&
    el.getClientRects().length > 0;
};
const norm = (v) =>
  String(v || '').replace(/\s+/gu, ' ').trim();

const composer = [...document.querySelectorAll(
  '#prompt-textarea,[data-testid="composer-text-input"],[contenteditable="true"][role="textbox"],.ProseMirror[contenteditable="true"],textarea'
)].find((el) => visible(el) && !el.closest('[aria-hidden="true"]'));

if (!composer) return 'NO_COMPOSER';

const current =
  composer.tagName === 'TEXTAREA' ||
  composer.tagName === 'INPUT'
    ? composer.value
    : (composer.innerText || composer.textContent || '');

return norm(current) === norm(expected)
  ? 'COMPOSER_MATCH'
  : 'COMPOSER_MISMATCH';
})())RECOVERED_JS";

// Reconstructed native glue. Original JavaScript tails are recovered from WebCoder.obj.
// No automatic retry, reload, or original-task resubmission is provided here.
void MarkSafeResumeUnknown(ProjectPane& pane, const std::wstring& signature,
                           const std::wstring& reason) {
    pane.lastRecoverySignature = signature;
    pane.recoveryPending = false;
    pane.recoveryStartedAt = 0;
    pane.safeResumeEnterDispatched = true;
    pane.statusDetail = L"안전 재개 전송 결과 불명 · UNKNOWN_NO_REPLAY: " + reason;
    SaveProject(pane);
    SetBrowserStatus(pane);
}

void FinishSafeResumeNotSent(ProjectPane& pane, const std::wstring& reason) {
    if (pane.safeResumeEnterDispatched) {
        MarkSafeResumeUnknown(pane, pane.lastRecoverySignature, reason);
        return;
    }
    pane.recoveryPending = false;
    pane.recoveryStartedAt = 0;
    pane.statusDetail = L"안전 재개 미전송: " + reason;
    SetBrowserStatus(pane);
}


void ClearExactRecoveryDraftOnConversationLimit(
    ProjectPane& pane
) {
    if (!pane.webview ||
        pane.state != BrowserState::ConversationLimit) {
        return;
    }

    const int index = pane.index;
    const std::wstring expected = kRecoveryPrompt;
    const std::wstring script =
        L"(() => { const expected = " +
        JsQuote(expected) + LR"JS(;
const visible = (el) => {
  if (!el) return false;
  const s = getComputedStyle(el);
  return s.display !== 'none' &&
    s.visibility !== 'hidden' &&
    el.getClientRects().length > 0;
};
const norm = (v) =>
  String(v || '').replace(/\s+/gu, ' ').trim();
const composer = [...document.querySelectorAll(
  '#prompt-textarea,[data-testid="composer-text-input"],[contenteditable="true"][role="textbox"],.ProseMirror[contenteditable="true"],textarea'
)].find((el) => visible(el) && !el.closest('[aria-hidden="true"]'));
if (!composer) return 'NO_COMPOSER';

const current =
  composer.tagName === 'TEXTAREA' ||
  composer.tagName === 'INPUT'
    ? composer.value
    : (composer.innerText || composer.textContent || '');

if (norm(current) !== norm(expected)) {
  return norm(current) ? 'USER_DRAFT_PRESERVED' : 'EMPTY';
}

if (composer.tagName === 'TEXTAREA' ||
    composer.tagName === 'INPUT') {
  const proto = composer.tagName === 'TEXTAREA'
    ? HTMLTextAreaElement.prototype
    : HTMLInputElement.prototype;
  const setter =
    Object.getOwnPropertyDescriptor(proto, 'value')?.set;
  if (setter) setter.call(composer, '');
  else composer.value = '';
} else {
  composer.textContent = '';
}
composer.dispatchEvent(new InputEvent(
  'input',
  { bubbles: true, inputType: 'deleteContentBackward', data: null }
));
composer.dispatchEvent(
  new Event('change', { bubbles: true })
);
return 'CLEARED';
})())JS";

    pane.webview->ExecuteScript(
        script.c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [index](HRESULT hr, LPCWSTR result) -> HRESULT {
                if (!g_main || !IsWindow(g_main)) {
                    return S_OK;
                }
                auto& p = g_projects[index];
                if (p.state !=
                    BrowserState::ConversationLimit) {
                    return S_OK;
                }
                if (SUCCEEDED(hr) &&
                    JsonStringPayload(result) ==
                        L"CLEARED") {
                    p.statusDetail =
                        L"Chat 대화 한도 도달 · "
                        L"자동 안전재개 초안 제거 · "
                        L"세션 인계 필요";
                    SaveProject(p);
                    SetBrowserStatus(p);
                }
                return S_OK;
            }).Get()
    );
}

void HandleConversationLimit(ProjectPane& pane) {
    if (pane.state != BrowserState::ConversationLimit) {
        return;
    }

    if (!pane.linkedChatUrl.empty() &&
        pane.currentUrl == pane.linkedChatUrl) {
        pane.conversationLimitReached = true;
    }

    if (pane.recoveryPending) {
        pane.recoveryPending = false;
        pane.recoveryStartedAt = 0;
        pane.recoveryBaselineUsers = -1;
        pane.safeResumeEnterDispatched = false;
        pane.safeResumeTargetUrl.clear();
    }
    ResetAutoRecoveryEvidence(pane);
    pane.statusDetail =
        L"Chat 대화 한도 도달 · "
        L"자동 안전재개 중단 · 세션 인계 필요";
    SaveProject(pane);
    ClearExactRecoveryDraftOnConversationLimit(pane);
}

void DispatchSafeResumeEnter(ProjectPane& pane, const std::wstring& signature,
                             int baseline) {
    if (!pane.webview || !pane.recoveryPending || pane.safeResumeEnterDispatched)
        return;
    if (pane.state == BrowserState::ConversationLimit) {
        FinishSafeResumeNotSent(pane, L"CONVERSATION_LIMIT");
        return;
    }
    if (pane.currentUrl != pane.safeResumeTargetUrl ||
        pane.linkedChatUrl != pane.safeResumeTargetUrl ||
        pane.handoffActive || pane.incidentActive) {
        FinishSafeResumeNotSent(pane, L"SCOPE_CHANGED");
        return;
    }
    // Persist the identity BEFORE the one and only Enter dispatch.
    pane.lastRecoverySignature = signature;
    pane.recoveryBaselineUsers = baseline;
    pane.recoveryStartedAt = GetTickCount64();
    SaveProject(pane);
    const auto section = ProjectSection(pane.index);
    HANDLE ini = CreateFileW(g_iniPath.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    const bool flushed = ini != INVALID_HANDLE_VALUE && FlushFileBuffers(ini) != FALSE;
    if (ini != INVALID_HANDLE_VALUE) CloseHandle(ini);
    if (!flushed || IniRead(section.c_str(), L"LastRecoverySignature", L"") != signature) {
        MarkSafeResumeUnknown(pane, signature, L"INTENT_PERSISTENCE_UNCONFIRMED");
        return;
    }
    pane.safeResumeEnterDispatched = true;
    const int index = pane.index;
    const std::wstring url = pane.safeResumeTargetUrl;
    const HRESULT dispatched = pane.webview->CallDevToolsProtocolMethod(
        L"Input.dispatchKeyEvent",
        LR"KEY({"type":"keyDown","key":"Enter","code":"Enter","windowsVirtualKeyCode":13,"nativeVirtualKeyCode":13,"autoRepeat":false})KEY",
        Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
            [index, signature, url](HRESULT hr, LPCWSTR) -> HRESULT {
                if (!g_main || !IsWindow(g_main)) return S_OK;
                auto& p = g_projects[index];
                if (FAILED(hr) || p.currentUrl != url) {
                    MarkSafeResumeUnknown(p, signature, L"ENTER_DISPATCH_UNCONFIRMED");
                } else {
                    p.statusDetail = L"상태확인 문구 전송 · receipt 확인 중";
                    SetBrowserStatus(p);
                }
                if (p.webview) {
                    p.webview->CallDevToolsProtocolMethod(
                        L"Input.dispatchKeyEvent",
                        LR"KEY({"type":"keyUp","key":"Enter","code":"Enter","windowsVirtualKeyCode":13,"nativeVirtualKeyCode":13})KEY",
                        nullptr);
                }
                return S_OK;
            }).Get());
    if (FAILED(dispatched))
        MarkSafeResumeUnknown(pane, signature, L"ENTER_CALL_FAILED");
}

void SendSafeResumeTrusted(ProjectPane& pane, const std::wstring& prompt,
                           const std::wstring& signature) {
    if (!pane.webview || pane.recoveryPending || pane.handoffActive ||
        pane.incidentActive || pane.state == BrowserState::ConversationLimit ||
        !IsConcreteChatUrl(pane.linkedChatUrl) ||
        pane.currentUrl != pane.linkedChatUrl ||
        signature == pane.lastRecoverySignature) return;
    const int index = pane.index;
    const int baseline = pane.userCount;
    const std::wstring url = pane.currentUrl;
    const std::wstring prefix = L"(() => { const expected = " + JsQuote(prompt) +
        L";const expectedUrl = " + JsQuote(url) +
        L";if(location.href !== expectedUrl)return 'SCOPE_CHANGED'";
    const std::wstring focus = prefix + kRecoveredSafeFocusTail;
    const std::wstring verify = prefix + kRecoveredSafeVerifyTail;
    const std::wstring insert = L"{\"text\":" + JsonQuote(prompt) + L"}";
    pane.recoveryPending = true;
    pane.recoveryStartedAt = GetTickCount64();
    pane.recoveryBaselineUsers = baseline;
    pane.safeResumeEnterDispatched = false;
    pane.safeResumeTargetUrl = url;
    pane.statusDetail = L"상태확인 문구 입력 준비 중";
    SetBrowserStatus(pane);
    const HRESULT focusHr = pane.webview->ExecuteScript(focus.c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [index, baseline, signature, url, verify, insert]
            (HRESULT hr, LPCWSTR result) -> HRESULT {
                if (!g_main || !IsWindow(g_main)) return S_OK;
                auto& p = g_projects[index];
                if (p.state == BrowserState::ConversationLimit) {
                    ClearExactRecoveryDraftOnConversationLimit(p);
                    return S_OK;
                }
                if (FAILED(hr) || JsonStringPayload(result) != L"COMPOSER_READY" ||
                    !p.recoveryPending || p.currentUrl != url) {
                    FinishSafeResumeNotSent(p, FAILED(hr) ? L"FOCUS_FAILED" : JsonStringPayload(result));
                    return S_OK;
                }
                const HRESULT insertHr = p.webview->CallDevToolsProtocolMethod(
                    L"Input.insertText", insert.c_str(),
                    Callback<ICoreWebView2CallDevToolsProtocolMethodCompletedHandler>(
                        [index, baseline, signature, url, verify](HRESULT inserted, LPCWSTR) -> HRESULT {
                            if (!g_main || !IsWindow(g_main)) return S_OK;
                            auto& q = g_projects[index];
                            if (q.state == BrowserState::ConversationLimit) {
                                ClearExactRecoveryDraftOnConversationLimit(q);
                                return S_OK;
                            }
                            if (FAILED(inserted) || !q.recoveryPending || q.currentUrl != url) {
                                FinishSafeResumeNotSent(q, L"INSERT_FAILED_OR_SCOPE_CHANGED");
                                return S_OK;
                            }
                            const HRESULT verifyHr = q.webview->ExecuteScript(verify.c_str(),
                                Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
                                    [index, baseline, signature, url](HRESULT checked, LPCWSTR value) -> HRESULT {
                                        if (!g_main || !IsWindow(g_main)) return S_OK;
                                        auto& v = g_projects[index];
                                        if (v.state == BrowserState::ConversationLimit) {
                                            ClearExactRecoveryDraftOnConversationLimit(v);
                                            return S_OK;
                                        }
                                        if (FAILED(checked) || JsonStringPayload(value) != L"COMPOSER_MATCH" ||
                                            !v.recoveryPending || v.currentUrl != url) {
                                            FinishSafeResumeNotSent(v, L"COMPOSER_MISMATCH_OR_SCOPE_CHANGED");
                                            return S_OK;
                                        }
                                        DispatchSafeResumeEnter(v, signature, baseline);
                                        return S_OK;
                                    }).Get());
                            if (FAILED(verifyHr)) FinishSafeResumeNotSent(q, L"VERIFY_CALL_FAILED");
                            return S_OK;
                        }).Get());
                if (FAILED(insertHr)) FinishSafeResumeNotSent(p, L"INSERT_CALL_FAILED");
                return S_OK;
            }).Get());
    if (FAILED(focusHr)) FinishSafeResumeNotSent(pane, L"FOCUS_CALL_FAILED");
}

void SafeResume(ProjectPane& pane) {
    if (!pane.webview || pane.recoveryPending) return;
    if (pane.state == BrowserState::ConversationLimit) {
        pane.statusDetail =
            L"Chat 대화 한도 도달 · 안전 재개 불가 · 세션 인계 필요";
        SaveProject(pane);
        SetBrowserStatus(pane);
        return;
    }
    if (pane.state != BrowserState::TurnTimeout &&
        pane.state != BrowserState::StalledSuspected &&
        pane.state != BrowserState::StreamError &&
        !pane.nextActionUncertain) {
        MessageBoxW(
            g_main,
            L"현재 상태는 안전 재개 대상이 아닙니다. TURN_TIMEOUT, STALLED?, STREAM_ERROR 또는 미확정 Next Action에서만 사용할 수 있습니다.",
            L"안전 재개",
            MB_OK | MB_ICONINFORMATION
        );
        return;
    }

    std::wstring signature =
        RecoveryEpisodeSignature(pane);
    if (!pane.lastRecoverySignature.empty() && pane.lastRecoverySignature == signature) {
        MessageBoxW(
            g_main,
            L"이 상태에는 이미 안전 재개문을 전송했거나 전송 결과가 불명확했습니다.\n중복 전송을 막기 위해 다시 보내지 않습니다.",
            L"NO-REPLAY",
            MB_OK | MB_ICONWARNING
        );
        return;
    }

    std::wstring prompt = kRecoveryPrompt;
    std::wstring message =
        L"현재 브라우저 상태: " + std::wstring(StateName(pane.state)) +
        L"\n\n원래 작업 프롬프트는 재전송하지 않습니다. 아래 고정 상태확인 문구만 1회 보냅니다.\n\n" +
        prompt;
    if (MessageBoxW(g_main, message.c_str(), L"안전 재개 확인", MB_YESNO | MB_ICONQUESTION) != IDYES) return;

    SendSafeResumeTrusted(pane, prompt, signature);
}

void FinishHandoffStarterNotSent(
    ProjectPane& pane,
    const std::wstring& reason
) {
    pane.handoffSendPending = false;
    pane.handoffSendIntentRecorded = false;
    pane.handoffStarterSent = false;
    pane.handoffStartedAt = 0;
    pane.handoffBaselineUsers = -1;
    pane.handoffBaselineTurns = -1;
    pane.handoffStatus = L"STARTER_NOT_SENT";
    pane.statusDetail = L"starter 미전송: " + reason;
    WriteHandoffPackage(pane, L"STARTER_NOT_SENT");
    SaveProject(pane);
    SetBrowserStatus(pane);
}

void MarkHandoffStarterUnknown(
    ProjectPane& pane,
    const std::wstring& reason
) {
    pane.handoffSendPending = false;
    pane.handoffUncertain = true;
    pane.handoffStatus = L"UNKNOWN_NO_REPLAY";
    pane.statusDetail =
        L"starter 전송 결과 불명 · NO-REPLAY: " + reason;
    WriteHandoffPackage(
        pane,
        L"STARTER_SUBMISSION_UNCONFIRMED"
    );
    SaveProject(pane);
    SetBrowserStatus(pane);
}

void DispatchHandoffStarterEnter(
    ProjectPane& pane,
    int baseline,
    int baselineTurns,
    const std::wstring& scopeUrl
) {
    if (!pane.webview ||
        !pane.handoffActive ||
        pane.handoffStarterSent ||
        pane.handoffUncertain ||
        pane.currentUrl != scopeUrl ||
        pane.currentUrl == pane.handoffSourceUrl ||
        (pane.state != BrowserState::Ready &&
         pane.state != BrowserState::Complete)) {
        FinishHandoffStarterNotSent(
            pane,
            L"HANDOFF_SCOPE_CHANGED_BEFORE_ENTER"
        );
        return;
    }

    pane.handoffSendIntentRecorded = true;
    pane.handoffBaselineUsers = baseline;
    pane.handoffBaselineTurns = baselineTurns;
    pane.handoffStartedAt = GetTickCount64();
    pane.handoffStatus = L"ENTER_DISPATCHING";
    pane.statusDetail = L"starter 자동 전송 중";
    WriteHandoffPackage(
        pane,
        L"STARTER_SEND_INTENT_RECORDED"
    );
    SaveProject(pane);

    HANDLE ini = CreateFileW(
        g_iniPath.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    const bool flushed =
        ini != INVALID_HANDLE_VALUE &&
        FlushFileBuffers(ini) != FALSE;
    if (ini != INVALID_HANDLE_VALUE) {
        CloseHandle(ini);
    }

    const auto section = ProjectSection(pane.index);
    if (!flushed ||
        IniRead(
            section.c_str(),
            L"HandoffSendIntentRecorded",
            L"0"
        ) != L"1" ||
        IniRead(
            section.c_str(),
            L"HandoffId",
            L""
        ) != pane.handoffId) {
        MarkHandoffStarterUnknown(
            pane,
            L"INTENT_PERSISTENCE_UNCONFIRMED"
        );
        return;
    }

    const int index = pane.index;
    const std::wstring keyDownParams =
        L"{\"type\":\"keyDown\","
        L"\"key\":\"Enter\","
        L"\"code\":\"Enter\","
        L"\"windowsVirtualKeyCode\":13,"
        L"\"nativeVirtualKeyCode\":13}";

    const HRESULT hr =
        pane.webview->CallDevToolsProtocolMethod(
            L"Input.dispatchKeyEvent",
            keyDownParams.c_str(),
            Callback<
                ICoreWebView2CallDevToolsProtocolMethodCompletedHandler
            >(
                [index, baseline, baselineTurns](
                    HRESULT errorCode,
                    LPCWSTR
                ) -> HRESULT {
                    auto& target = g_projects[index];
                    if (FAILED(errorCode)) {
                        MarkHandoffStarterUnknown(
                            target,
                            L"CDP_ENTER_KEYDOWN_FAILED"
                        );
                        return S_OK;
                    }

                    target.handoffSendPending = false;
                    target.handoffStarterSent = true;
                    target.handoffBaselineUsers = baseline;
                    target.handoffBaselineTurns = baselineTurns;
                    target.handoffStatus = L"starter 확인 중";
                    target.statusDetail =
                        L"starter 전송 · receipt 확인 중";
                    WriteHandoffPackage(
                        target,
                        L"STARTER_SENT"
                    );
                    SaveProject(target);
                    SetBrowserStatus(target);

                    if (target.webview) {
                        const std::wstring keyUpParams =
                            L"{\"type\":\"keyUp\","
                            L"\"key\":\"Enter\","
                            L"\"code\":\"Enter\","
                            L"\"windowsVirtualKeyCode\":13,"
                            L"\"nativeVirtualKeyCode\":13}";
                        target.webview->CallDevToolsProtocolMethod(
                            L"Input.dispatchKeyEvent",
                            keyUpParams.c_str(),
                            nullptr
                        );
                    }
                    return S_OK;
                }).Get()
        );

    if (FAILED(hr)) {
        pane.handoffSendIntentRecorded = false;
        FinishHandoffStarterNotSent(
            pane,
            L"CDP_ENTER_DISPATCH_FAILED"
        );
    }
}

void SendHandoffStarter(ProjectPane& pane) {
    if (!pane.webview ||
        !pane.handoffActive ||
        pane.handoffStarterSent ||
        pane.handoffSendPending ||
        pane.handoffSendIntentRecorded ||
        pane.handoffUncertain) {
        return;
    }
    if (pane.currentUrl == pane.handoffSourceUrl) return;
    if (pane.state != BrowserState::Ready &&
        pane.state != BrowserState::Complete) {
        return;
    }

    if (!pane.handoffAutoStarterAttempted) {
        pane.handoffAutoStarterAttempted = true;
        SaveProject(pane);
    }

    const std::wstring prompt = BuildHandoffStarter(pane);
    const std::wstring scopeUrl = pane.currentUrl;
    const std::wstring focusScript =
        L"(() => { const expected = " +
        JsQuote(prompt) + LR"JS(;
const visible = (el) => {
  if (!el) return false;
  const s = getComputedStyle(el);
  return s.display !== 'none' &&
    s.visibility !== 'hidden' &&
    el.getClientRects().length > 0;
};
const norm = (v) =>
  String(v || '').replace(/\s+/gu, ' ').trim();

const composer = [...document.querySelectorAll(
  '#prompt-textarea,[data-testid="composer-text-input"],[contenteditable="true"][role="textbox"],.ProseMirror[contenteditable="true"],textarea'
)].find((el) => visible(el) && !el.closest('[aria-hidden="true"]'));

if (!composer) return 'NO_COMPOSER';

const current =
  composer.tagName === 'TEXTAREA' ||
  composer.tagName === 'INPUT'
    ? composer.value
    : (composer.innerText || composer.textContent || '');

if (norm(current) &&
    norm(current) !== norm(expected)) {
  return 'DRAFT_CONFLICT';
}

composer.focus();
if (composer.tagName === 'TEXTAREA' ||
    composer.tagName === 'INPUT') {
  composer.select();
} else {
  const range = document.createRange();
  range.selectNodeContents(composer);
  const selection = window.getSelection();
  selection.removeAllRanges();
  selection.addRange(range);
}
return 'COMPOSER_READY';
})())JS";

    const std::wstring insertParams =
        L"{\"text\":" + JsonQuote(prompt) + L"}";

    const std::wstring verifyScript =
        L"(() => { const expected = " +
        JsQuote(prompt) + LR"JS(;
const visible = (el) => {
  if (!el) return false;
  const s = getComputedStyle(el);
  return s.display !== 'none' &&
    s.visibility !== 'hidden' &&
    el.getClientRects().length > 0;
};
const norm = (v) =>
  String(v || '').replace(/\s+/gu, ' ').trim();
const composer = [...document.querySelectorAll(
  '#prompt-textarea,[data-testid="composer-text-input"],[contenteditable="true"][role="textbox"],.ProseMirror[contenteditable="true"],textarea'
)].find((el) => visible(el) && !el.closest('[aria-hidden="true"]'));
if (!composer) return 'NO_COMPOSER';
const current =
  composer.tagName === 'TEXTAREA' ||
  composer.tagName === 'INPUT'
    ? composer.value
    : (composer.innerText || composer.textContent || '');
return norm(current) === norm(expected)
  ? 'COMPOSER_MATCH'
  : 'COMPOSER_MISMATCH';
})())JS";

    const int index = pane.index;
    const int baseline = pane.userCount;
    const int baselineTurns = pane.conversationTurnCount;
    pane.handoffSendPending = true;
    pane.handoffStatus = L"COMPOSER_FOCUSING";
    pane.statusDetail = L"starter 입력 준비 중";
    WriteHandoffPackage(
        pane,
        L"STARTER_COMPOSER_PREPARING"
    );
    SaveProject(pane);
    SetBrowserStatus(pane);

    pane.webview->ExecuteScript(
        focusScript.c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [index, baseline, baselineTurns, scopeUrl, insertParams, verifyScript](
                HRESULT errorCode,
                LPCWSTR resultObjectAsJson
            ) -> HRESULT {
                auto& target = g_projects[index];
                if (!target.handoffActive ||
                    target.handoffUncertain ||
                    target.currentUrl != scopeUrl) {
                    FinishHandoffStarterNotSent(
                        target,
                        L"HANDOFF_SCOPE_CHANGED_DURING_FOCUS"
                    );
                    return S_OK;
                }
                if (FAILED(errorCode)) {
                    FinishHandoffStarterNotSent(
                        target,
                        L"COMPOSER_FOCUS_FAILED"
                    );
                    return S_OK;
                }

                const std::wstring result =
                    JsonStringPayload(resultObjectAsJson);
                if (result != L"COMPOSER_READY") {
                    FinishHandoffStarterNotSent(
                        target,
                        result.empty()
                            ? L"COMPOSER_FOCUS_UNKNOWN"
                            : result
                    );
                    return S_OK;
                }

                target.handoffStatus = L"CDP_INSERTING";
                target.statusDetail = L"starter 입력 중";
                SaveProject(target);
                SetBrowserStatus(target);

                const HRESULT insertHr =
                    target.webview->CallDevToolsProtocolMethod(
                        L"Input.insertText",
                        insertParams.c_str(),
                        Callback<
                            ICoreWebView2CallDevToolsProtocolMethodCompletedHandler
                        >(
                            [index, baseline, baselineTurns, scopeUrl, verifyScript](
                                HRESULT insertError,
                                LPCWSTR
                            ) -> HRESULT {
                                auto& pane2 =
                                    g_projects[index];
                                if (!pane2.handoffActive ||
                                    pane2.handoffUncertain ||
                                    pane2.currentUrl != scopeUrl) {
                                    FinishHandoffStarterNotSent(
                                        pane2,
                                        L"HANDOFF_SCOPE_CHANGED_DURING_INSERT"
                                    );
                                    return S_OK;
                                }
                                if (FAILED(insertError)) {
                                    FinishHandoffStarterNotSent(
                                        pane2,
                                        L"CDP_INSERT_FAILED"
                                    );
                                    return S_OK;
                                }

                                const HRESULT verifyHr =
                                    pane2.webview->ExecuteScript(
                                        verifyScript.c_str(),
                                        Callback<
                                            ICoreWebView2ExecuteScriptCompletedHandler
                                        >(
                                            [index, baseline, baselineTurns, scopeUrl](
                                                HRESULT verifyError,
                                                LPCWSTR verifyJson
                                            ) -> HRESULT {
                                                auto& pane3 =
                                                    g_projects[index];
                                                if (!pane3.handoffActive ||
                                                    pane3.handoffUncertain ||
                                                    pane3.currentUrl != scopeUrl) {
                                                    FinishHandoffStarterNotSent(
                                                        pane3,
                                                        L"HANDOFF_SCOPE_CHANGED_DURING_VERIFY"
                                                    );
                                                    return S_OK;
                                                }
                                                if (FAILED(verifyError)) {
                                                    FinishHandoffStarterNotSent(
                                                        pane3,
                                                        L"COMPOSER_VERIFY_FAILED"
                                                    );
                                                    return S_OK;
                                                }

                                                const std::wstring verify =
                                                    JsonStringPayload(
                                                        verifyJson
                                                    );
                                                if (verify !=
                                                    L"COMPOSER_MATCH") {
                                                    FinishHandoffStarterNotSent(
                                                        pane3,
                                                        verify.empty()
                                                            ? L"COMPOSER_VERIFY_UNKNOWN"
                                                            : verify
                                                    );
                                                    return S_OK;
                                                }

                                                DispatchHandoffStarterEnter(
                                                    pane3,
                                                    baseline,
                                                    baselineTurns,
                                                    scopeUrl
                                                );
                                                return S_OK;
                                            }).Get()
                                    );
                                if (FAILED(verifyHr)) {
                                    FinishHandoffStarterNotSent(
                                        pane2,
                                        L"COMPOSER_VERIFY_DISPATCH_FAILED"
                                    );
                                }
                                return S_OK;
                            }).Get()
                    );
                if (FAILED(insertHr)) {
                    FinishHandoffStarterNotSent(
                        target,
                        L"CDP_INSERT_DISPATCH_FAILED"
                    );
                }
                return S_OK;
            }).Get()
    );
}


void SendRecoveryStarter(ProjectPane& pane) {
    if (!pane.webview ||
        !pane.incidentActive ||
        !IsConcreteChatUrl(pane.recoveryChatUrl) ||
        pane.currentUrl != pane.recoveryChatUrl ||
        pane.recoveryStarterSent ||
        pane.recoverySendPending ||
        pane.recoverySendIntentRecorded ||
        pane.recoveryUncertain) {
        return;
    }
    if (pane.state != BrowserState::Ready &&
        pane.state != BrowserState::Complete) {
        return;
    }

    const std::wstring prompt = BuildRecoveryStarter(pane);
    const std::wstring script = L"(() => { const text = " + JsQuote(prompt) + LR"JS(;
const visible = (el) => {
  if (!el) return false;
  const s = getComputedStyle(el);
  return s.display !== 'none' && s.visibility !== 'hidden' && el.getClientRects().length > 0;
};
const composer = [...document.querySelectorAll(
  '#prompt-textarea,[data-testid="composer-text-input"],[contenteditable="true"][role="textbox"],.ProseMirror[contenteditable="true"],textarea'
)].find((el) => visible(el) && !el.closest('[aria-hidden="true"]'));
if (!composer) return 'NO_COMPOSER';
composer.focus();
const setValue = (value) => {
  if (composer.tagName === 'TEXTAREA' || composer.tagName === 'INPUT') {
    const proto = composer.tagName === 'TEXTAREA'
      ? HTMLTextAreaElement.prototype
      : HTMLInputElement.prototype;
    const setter = Object.getOwnPropertyDescriptor(proto, 'value')?.set;
    if (setter) setter.call(composer, value); else composer.value = value;
  } else {
    composer.textContent = value;
  }
  composer.dispatchEvent(new InputEvent(
    'input',
    { bubbles: true, inputType: 'insertText', data: value }
  ));
  composer.dispatchEvent(new Event('change', { bubbles: true }));
};
setValue(text);
const send = [...document.querySelectorAll(
  'button[data-testid="send-button"],button[aria-label="메시지 보내기"],button[aria-label="Send message"]'
)].find(visible);
if (!send || send.disabled || send.getAttribute('aria-disabled') === 'true') {
  setValue('');
  return 'SEND_NOT_READY';
}
send.click();
return 'SENT';
})())JS";

    const int index = pane.index;
    const int baseline = pane.userCount;
    pane.recoverySendPending = true;
    pane.recoverySendIntentRecorded = true;
    pane.incidentStatus = L"STARTER_SEND_INTENT";
    WriteIncidentPackage(pane, L"STARTER_SEND_INTENT_RECORDED");
    SaveProject(pane);
    SetBrowserStatus(pane);

    pane.webview->ExecuteScript(
        script.c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [index, baseline](HRESULT errorCode, LPCWSTR resultObjectAsJson) -> HRESULT {
                auto& target = g_projects[index];
                target.recoverySendPending = false;

                if (FAILED(errorCode)) {
                    target.recoveryUncertain = true;
                    target.incidentStatus = L"UNKNOWN_NO_REPLAY";
                    target.statusDetail = L"Recovery starter 결과 불명";
                    WriteIncidentPackage(
                        target,
                        L"STARTER_EXECUTION_UNCONFIRMED"
                    );
                    SaveProject(target);
                    SetBrowserStatus(target);
                    return S_OK;
                }

                const std::wstring result =
                    JsonStringPayload(resultObjectAsJson);

                if (result == L"SENT") {
                    target.recoveryStarterSent = true;
                    target.recoverySessionStartedAt = GetTickCount64();
                    target.recoverySessionBaselineUsers = baseline;
                    target.incidentStatus = L"STARTER_CONFIRMING";
                    WriteIncidentPackage(target, L"STARTER_SENT");
                    SaveProject(target);
                } else if (
                    result == L"NO_COMPOSER" ||
                    result == L"SEND_NOT_READY"
                ) {
                    target.recoverySendIntentRecorded = false;
                    target.incidentStatus = L"RECOVERY_CHAT_READY";
                    target.statusDetail =
                        L"Recovery starter 미전송: " + result;
                    WriteIncidentPackage(target, L"STARTER_NOT_SENT");
                    SaveProject(target);
                } else {
                    target.recoveryUncertain = true;
                    target.incidentStatus = L"UNKNOWN_NO_REPLAY";
                    target.statusDetail =
                        L"Recovery starter 결과 불명: " + result;
                    WriteIncidentPackage(
                        target,
                        L"STARTER_SUBMISSION_UNCONFIRMED"
                    );
                    SaveProject(target);
                }

                SetBrowserStatus(target);
                return S_OK;
            }).Get()
    );
}

void SendRecoveryContinue(ProjectPane& pane) {
    if (!pane.webview ||
        !pane.incidentActive ||
        !pane.recoveryVerified ||
        pane.recoveryContinueSent ||
        pane.recoveryContinueSendPending ||
        pane.recoveryContinueSendIntentRecorded ||
        pane.recoveryContinueUncertain ||
        !IsConcreteChatUrl(pane.linkedChatUrl) ||
        pane.currentUrl != pane.linkedChatUrl) {
        return;
    }
    if (pane.state != BrowserState::Ready &&
        pane.state != BrowserState::Complete) {
        return;
    }

    const std::wstring prompt = RecoveryContinuePrompt(pane);
    const std::wstring script = L"(() => { const text = " + JsQuote(prompt) + LR"JS(;
const visible = (el) => {
  if (!el) return false;
  const s = getComputedStyle(el);
  return s.display !== 'none' && s.visibility !== 'hidden' && el.getClientRects().length > 0;
};
const composer = [...document.querySelectorAll(
  '#prompt-textarea,[data-testid="composer-text-input"],[contenteditable="true"][role="textbox"],.ProseMirror[contenteditable="true"],textarea'
)].find((el) => visible(el) && !el.closest('[aria-hidden="true"]'));
if (!composer) return 'NO_COMPOSER';
composer.focus();
const setValue = (value) => {
  if (composer.tagName === 'TEXTAREA' || composer.tagName === 'INPUT') {
    const proto = composer.tagName === 'TEXTAREA'
      ? HTMLTextAreaElement.prototype
      : HTMLInputElement.prototype;
    const setter = Object.getOwnPropertyDescriptor(proto, 'value')?.set;
    if (setter) setter.call(composer, value); else composer.value = value;
  } else {
    composer.textContent = value;
  }
  composer.dispatchEvent(new InputEvent(
    'input',
    { bubbles: true, inputType: 'insertText', data: value }
  ));
  composer.dispatchEvent(new Event('change', { bubbles: true }));
};
setValue(text);
const send = [...document.querySelectorAll(
  'button[data-testid="send-button"],button[aria-label="메시지 보내기"],button[aria-label="Send message"]'
)].find(visible);
if (!send || send.disabled || send.getAttribute('aria-disabled') === 'true') {
  setValue('');
  return 'SEND_NOT_READY';
}
send.click();
return 'SENT';
})())JS";

    const int index = pane.index;
    const int baseline = pane.userCount;
    pane.recoveryContinueSendPending = true;
    pane.recoveryContinueSendIntentRecorded = true;
    pane.incidentStatus = L"CONTINUE_SEND_INTENT";
    WriteIncidentPackage(pane, L"CONTINUE_SEND_INTENT_RECORDED");
    SaveProject(pane);
    SetBrowserStatus(pane);

    pane.webview->ExecuteScript(
        script.c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [index, baseline](HRESULT errorCode, LPCWSTR resultObjectAsJson) -> HRESULT {
                auto& target = g_projects[index];
                target.recoveryContinueSendPending = false;

                if (FAILED(errorCode)) {
                    target.recoveryContinueUncertain = true;
                    target.incidentStatus = L"CONTINUE_UNKNOWN_NO_REPLAY";
                    WriteIncidentPackage(
                        target,
                        L"CONTINUE_EXECUTION_UNCONFIRMED"
                    );
                    SaveProject(target);
                    SetBrowserStatus(target);
                    return S_OK;
                }

                const std::wstring result =
                    JsonStringPayload(resultObjectAsJson);

                if (result == L"SENT") {
                    target.recoveryContinueSent = true;
                    target.recoveryContinueStartedAt = GetTickCount64();
                    target.recoveryContinueBaselineUsers = baseline;
                    target.incidentStatus = L"CONTINUE_CONFIRMING";
                    WriteIncidentPackage(target, L"CONTINUE_SENT");
                    SaveProject(target);
                } else if (
                    result == L"NO_COMPOSER" ||
                    result == L"SEND_NOT_READY"
                ) {
                    target.recoveryContinueSendIntentRecorded = false;
                    target.statusDetail =
                        L"복구 반영 문구 미전송: " + result;
                    WriteIncidentPackage(target, L"CONTINUE_NOT_SENT");
                    SaveProject(target);
                } else {
                    target.recoveryContinueUncertain = true;
                    target.incidentStatus = L"CONTINUE_UNKNOWN_NO_REPLAY";
                    WriteIncidentPackage(
                        target,
                        L"CONTINUE_SUBMISSION_UNCONFIRMED"
                    );
                    SaveProject(target);
                }

                SetBrowserStatus(target);
                return S_OK;
            }).Get()
    );
}



void MarkNextActionUnknown(ProjectPane& pane, const std::wstring& detail);

void FinishNextActionNotSent(
    ProjectPane& pane,
    const std::wstring& reason
) {
    if (pane.nextActionEnterDispatched) {
        MarkNextActionUnknown(
            pane,
            L"Enter dispatch result unconfirmed: " + reason
        );
        return;
    }

    const bool returnToMain =
        NextActionNeedsMainReturn(pane);

    pane.nextActionPending = false;
    pane.nextActionSendIntentRecorded = false;
    pane.nextActionAwaitingSendButton = false;
    pane.nextActionSendButtonAttempts = 0;
    pane.nextActionStartedAt = 0;
    pane.pendingNextActionSignature.clear();
    pane.pendingNextActionKey.clear();
    pane.nextActionStatus = L"NOT_SENT_" + reason;
    pane.statusDetail = L"다음 작업 미전송: " + reason;

    if (returnToMain &&
        pane.webview &&
        IsConcreteChatUrl(pane.linkedChatUrl)) {
        pane.currentUrl = pane.linkedChatUrl;
        pane.state = BrowserState::Unknown;
        pane.statusDetail += L" · MAIN 복귀 중";
        pane.webview->Navigate(
            pane.linkedChatUrl.c_str()
        );
    }

    SaveProject(pane);
    SetBrowserStatus(pane);
}

void MarkNextActionUnknown(
    ProjectPane& pane,
    const std::wstring& detail
) {
    pane.nextActionPending = false;
    pane.nextActionUncertain = true;
    pane.nextActionAwaitingSendButton = false;
    pane.nextActionSendButtonAttempts = 0;
    pane.lastNextActionSignature =
        pane.pendingNextActionSignature;
    pane.lastNextActionKey =
        pane.pendingNextActionKey;
    pane.nextActionStatus = L"UNKNOWN_NO_REPLAY";
    pane.statusDetail = detail + L" · NO-REPLAY";
    SaveProject(pane);
    SetBrowserStatus(pane);
}

void DispatchNextActionEnterFocused(ProjectPane& pane) {
    if (pane.nextActionEnterDispatched) return;
    if (!pane.webview ||
        !pane.nextActionPending ||
        pane.currentUrl != pane.linkedChatUrl) {
        FinishNextActionNotSent(
            pane,
            L"MAIN_CHAT_CHANGED"
        );
        return;
    }

    pane.nextActionEnterDispatched = true;
    pane.nextActionSendIntentRecorded = true;
    pane.nextActionStatus = L"ENTER_DISPATCHING";
    SaveProject(pane);
    HANDLE ini = CreateFileW(g_iniPath.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    const bool flushed = ini != INVALID_HANDLE_VALUE && FlushFileBuffers(ini) != FALSE;
    if (ini != INVALID_HANDLE_VALUE) CloseHandle(ini);
    const auto section = ProjectSection(pane.index);
    if (!flushed || IniRead(section.c_str(), L"PendingNextActionSignature", L"") != pane.pendingNextActionSignature) {
        MarkNextActionUnknown(pane, L"INTENT_PERSISTENCE_UNCONFIRMED");
        return;
    }
    const int index = pane.index;
    const std::wstring keyDownParams =
        L"{\"type\":\"keyDown\","
        L"\"key\":\"Enter\","
        L"\"code\":\"Enter\","
        L"\"windowsVirtualKeyCode\":13,"
        L"\"nativeVirtualKeyCode\":13}";

    const HRESULT hr =
        pane.webview->CallDevToolsProtocolMethod(
            L"Input.dispatchKeyEvent",
            keyDownParams.c_str(),
            Callback<
                ICoreWebView2CallDevToolsProtocolMethodCompletedHandler
            >(
                [index](
                    HRESULT errorCode,
                    LPCWSTR
                ) -> HRESULT {
                    auto& target = g_projects[index];

                    if (FAILED(errorCode)) {
                        FinishNextActionNotSent(
                            target,
                            L"CDP_ENTER_KEYDOWN_FAILED"
                        );
                        return S_OK;
                    }

                    target.nextActionStatus =
                        L"SUBMITTED_CONFIRMING";
                    target.statusDetail =
                        L"다음 작업 전송 receipt 확인 중";
                    SaveProject(target);
                    SetBrowserStatus(target);

                    const std::wstring keyUpParams =
                        L"{\"type\":\"keyUp\","
                        L"\"key\":\"Enter\","
                        L"\"code\":\"Enter\","
                        L"\"windowsVirtualKeyCode\":13,"
                        L"\"nativeVirtualKeyCode\":13}";

                    target.webview->CallDevToolsProtocolMethod(
                        L"Input.dispatchKeyEvent",
                        keyUpParams.c_str(),
                        Callback<
                            ICoreWebView2CallDevToolsProtocolMethodCompletedHandler
                        >(
                            [](HRESULT, LPCWSTR) -> HRESULT {
                                return S_OK;
                            }).Get()
                    );
                    return S_OK;
                }).Get()
        );

    if (FAILED(hr)) {
        FinishNextActionNotSent(
            pane,
            L"CDP_ENTER_DISPATCH_FAILED"
        );
    }
}

void DispatchNextActionEnter(ProjectPane& pane) {
    if (pane.nextActionEnterDispatched) return;

    if (!pane.webview ||
        !pane.nextActionPending ||
        pane.currentUrl != pane.linkedChatUrl) {
        FinishNextActionNotSent(
            pane,
            L"MAIN_CHAT_CHANGED_BEFORE_ENTER"
        );
        return;
    }

    pane.nextActionStatus = L"ENTER_FOCUS_VERIFYING";
    pane.statusDetail = L"다음 작업 전송 직전 포커스 확인 중";
    SaveProject(pane);
    SetBrowserStatus(pane);

    const int index = pane.index;
    const std::wstring focusScript =
        NextActionComposerFocusScript();

    const HRESULT focusHr =
        pane.webview->ExecuteScript(
            focusScript.c_str(),
            Callback<
                ICoreWebView2ExecuteScriptCompletedHandler
            >(
                [index](
                    HRESULT errorCode,
                    LPCWSTR resultObjectAsJson
                ) -> HRESULT {
                    auto& target = g_projects[index];

                    if (FAILED(errorCode)) {
                        FinishNextActionNotSent(
                            target,
                            L"PRE_ENTER_FOCUS_CHECK_FAILED"
                        );
                        return S_OK;
                    }

                    if (!target.webview ||
                        !target.nextActionPending ||
                        target.currentUrl !=
                            target.linkedChatUrl) {
                        FinishNextActionNotSent(
                            target,
                            L"MAIN_CHAT_CHANGED_BEFORE_ENTER"
                        );
                        return S_OK;
                    }

                    const std::wstring result =
                        JsonStringPayload(
                            resultObjectAsJson
                        );
                    if (result != L"COMPOSER_FOCUSED") {
                        FinishNextActionNotSent(
                            target,
                            result.empty()
                                ? L"PRE_ENTER_FOCUS_UNKNOWN"
                                : result
                        );
                        return S_OK;
                    }

                    DispatchNextActionEnterFocused(
                        target
                    );
                    return S_OK;
                }).Get()
        );

    if (FAILED(focusHr)) {
        FinishNextActionNotSent(
            pane,
            L"PRE_ENTER_FOCUS_DISPATCH_FAILED"
        );
    }
}

void SendNextAction(ProjectPane& pane) {
    if (!pane.webview ||
        !pane.nextActionButton ||
        pane.nextActionPending ||
        pane.nextActionUncertain ||
        pane.nextActionSendIntentRecorded ||
        pane.handoffActive ||
        pane.incidentActive ||
        pane.recoveryPending) {
        return;
    }

    if (pane.currentUrl != pane.linkedChatUrl) {
        if (pane.webview &&
            IsConcreteChatUrl(pane.linkedChatUrl)) {
            pane.currentUrl = pane.linkedChatUrl;
            pane.state = BrowserState::Unknown;
            pane.statusDetail =
                L"다음 작업은 아직 미전송 · MAIN 복귀 중";
            pane.webview->Navigate(
                pane.linkedChatUrl.c_str()
            );
        } else {
            pane.statusDetail =
                L"다음 작업은 MAIN Chat에서만 시작할 수 있습니다.";
        }
        SetBrowserStatus(pane);
        return;
    }

    if (pane.state != BrowserState::Ready &&
        pane.state != BrowserState::Complete) {
        return;
    }

    const NextActionPlan plan = ResolveNextAction(pane);
    if (!plan.ok) {
        MessageBoxW(
            g_main,
            plan.blocker.c_str(),
            L"다음 작업 · preflight 차단",
            MB_OK | MB_ICONWARNING
        );
        pane.nextActionStatus = L"PREFLIGHT_BLOCKED";
        pane.statusDetail =
            L"다음 작업 차단 · checkpoint 확인 필요";
        SetBrowserStatus(pane);
        return;
    }

    const std::wstring signature =
        NextActionSignature(pane, plan);
    if ((!pane.lastNextActionSignature.empty() && signature == pane.lastNextActionSignature) ||
        (!pane.lastNextActionKey.empty() && pane.lastNextActionKey == plan.action)) {
        MessageBoxW(
            g_main,
            L"현재 checkpoint/turn 상태에는 이미 다음 작업을 "
            L"전송했거나 전송 결과가 불명확했습니다. "
            L"중복 실행을 막기 위해 다시 보내지 않습니다.",
            L"다음 작업 · NO-REPLAY",
            MB_OK | MB_ICONWARNING
        );
        return;
    }

    if (pane.taskEdit && !plan.memo.empty()) {
        SetWindowTextW(
            pane.taskEdit,
            plan.memo.c_str()
        );
        pane.taskTooltipText = plan.memo;
    }

    pane.nextActionEnterDispatched = false;
    const std::wstring prompt =
        BuildNextActionPrompt(plan);

    const std::wstring focusScript =
        L"(() => { const expected = " +
        JsQuote(prompt) + LR"JS(;
const visible = (el) => {
  if (!el) return false;
  const s = getComputedStyle(el);
  return s.display !== 'none' &&
    s.visibility !== 'hidden' &&
    el.getClientRects().length > 0;
};
const norm = (v) =>
  String(v || '').replace(/\s+/gu, ' ').trim();

const composer = [...document.querySelectorAll(
  '#prompt-textarea,[data-testid="composer-text-input"],[contenteditable="true"][role="textbox"],.ProseMirror[contenteditable="true"],textarea'
)].find((el) => visible(el) && !el.closest('[aria-hidden="true"]'));

if (!composer) return 'NO_COMPOSER';

const current =
  composer.tagName === 'TEXTAREA' ||
  composer.tagName === 'INPUT'
    ? composer.value
    : (composer.innerText || composer.textContent || '');

if (norm(current) &&
    norm(current) !== norm(expected)) {
  return 'DRAFT_CONFLICT';
}

composer.focus();

if (composer.tagName === 'TEXTAREA' ||
    composer.tagName === 'INPUT') {
  composer.select();
} else {
  const range = document.createRange();
  range.selectNodeContents(composer);
  const selection = window.getSelection();
  selection.removeAllRanges();
  selection.addRange(range);
}

return 'COMPOSER_READY';
})())JS";

    const std::wstring insertParams =
        L"{\"text\":" + JsonQuote(prompt) + L"}";

    const std::wstring verifyScript =
        L"(() => { const expected = " +
        JsQuote(prompt) + LR"JS(;
const visible = (el) => {
  if (!el) return false;
  const s = getComputedStyle(el);
  return s.display !== 'none' &&
    s.visibility !== 'hidden' &&
    el.getClientRects().length > 0;
};
const norm = (v) =>
  String(v || '').replace(/\s+/gu, ' ').trim();

const composer = [...document.querySelectorAll(
  '#prompt-textarea,[data-testid="composer-text-input"],[contenteditable="true"][role="textbox"],.ProseMirror[contenteditable="true"],textarea'
)].find((el) => visible(el) && !el.closest('[aria-hidden="true"]'));

if (!composer) return 'NO_COMPOSER';

const current =
  composer.tagName === 'TEXTAREA' ||
  composer.tagName === 'INPUT'
    ? composer.value
    : (composer.innerText || composer.textContent || '');

if (norm(current) !== norm(expected)) {
  return 'COMPOSER_MISMATCH';
}

try {
  composer.focus({preventScroll: true});
} catch (_) {
  composer.focus();
}

const active = document.activeElement;
const ownsFocus =
  active === composer ||
  (active && composer.contains(active));

return ownsFocus
  ? 'COMPOSER_MATCH'
  : 'COMPOSER_FOCUS_LOST';
})())JS";

    const int index = pane.index;
    const int baseline = pane.userCount;
    pane.nextActionPending = true;
    pane.nextActionSendIntentRecorded = true;
    pane.nextActionAwaitingSendButton = false;
    pane.nextActionSendButtonAttempts = 0;
    pane.nextActionBaselineUsers = baseline;
    pane.nextActionStartedAt = GetTickCount64();
    pane.pendingNextActionSignature = signature;
    pane.pendingNextActionKey = plan.action;
    pane.nextActionStatus = L"COMPOSER_FOCUSING";
    pane.statusDetail = L"다음 작업 입력 준비 중";
    SaveProject(pane);
    SetBrowserStatus(pane);

    pane.webview->ExecuteScript(
        focusScript.c_str(),
        Callback<ICoreWebView2ExecuteScriptCompletedHandler>(
            [index, insertParams, verifyScript](
                HRESULT errorCode,
                LPCWSTR resultObjectAsJson
            ) -> HRESULT {
                auto& target = g_projects[index];

                if (FAILED(errorCode)) {
                    FinishNextActionNotSent(
                        target,
                        L"COMPOSER_FOCUS_FAILED"
                    );
                    return S_OK;
                }

                const std::wstring result =
                    JsonStringPayload(resultObjectAsJson);

                if (result != L"COMPOSER_READY") {
                    FinishNextActionNotSent(
                        target,
                        result.empty()
                            ? L"COMPOSER_FOCUS_UNKNOWN"
                            : result
                    );
                    return S_OK;
                }

                target.nextActionStatus =
                    L"CDP_INSERTING";
                target.statusDetail =
                    L"다음 작업 입력 중";
                SaveProject(target);
                SetBrowserStatus(target);

                const HRESULT insertHr =
                    target.webview->CallDevToolsProtocolMethod(
                        L"Input.insertText",
                        insertParams.c_str(),
                        Callback<
                            ICoreWebView2CallDevToolsProtocolMethodCompletedHandler
                        >(
                            [index, verifyScript](
                                HRESULT insertError,
                                LPCWSTR
                            ) -> HRESULT {
                                auto& pane2 =
                                    g_projects[index];

                                if (FAILED(insertError)) {
                                    FinishNextActionNotSent(
                                        pane2,
                                        L"CDP_INSERT_FAILED"
                                    );
                                    return S_OK;
                                }

                                const HRESULT verifyHr =
                                    pane2.webview->ExecuteScript(
                                        verifyScript.c_str(),
                                        Callback<
                                            ICoreWebView2ExecuteScriptCompletedHandler
                                        >(
                                            [index](
                                                HRESULT verifyError,
                                                LPCWSTR verifyJson
                                            ) -> HRESULT {
                                                auto& pane3 =
                                                    g_projects[index];

                                                if (FAILED(verifyError)) {
                                                    FinishNextActionNotSent(
                                                        pane3,
                                                        L"COMPOSER_VERIFY_FAILED"
                                                    );
                                                    return S_OK;
                                                }

                                                const std::wstring verify =
                                                    JsonStringPayload(
                                                        verifyJson
                                                    );

                                                if (verify !=
                                                    L"COMPOSER_MATCH") {
                                                    FinishNextActionNotSent(
                                                        pane3,
                                                        verify.empty()
                                                            ? L"COMPOSER_VERIFY_UNKNOWN"
                                                            : verify
                                                    );
                                                    return S_OK;
                                                }

                                                pane3.nextActionStatus =
                                                    L"ENTER_DISPATCHING";
                                                pane3.statusDetail =
                                                    L"다음 작업 자동 전송 중";
                                                SaveProject(pane3);
                                                SetBrowserStatus(pane3);
                                                DispatchNextActionEnter(
                                                    pane3
                                                );
                                                return S_OK;
                                            }).Get()
                                    );

                                if (FAILED(verifyHr)) {
                                    FinishNextActionNotSent(
                                        pane2,
                                        L"COMPOSER_VERIFY_DISPATCH_FAILED"
                                    );
                                }
                                return S_OK;
                            }).Get()
                    );

                if (FAILED(insertHr)) {
                    FinishNextActionNotSent(
                        target,
                        L"CDP_INSERT_DISPATCH_FAILED"
                    );
                }
                return S_OK;
            }).Get()
    );
}

// Layout reconstructed from approved v0.7/v0.8 control order and measured spacing.
constexpr int kCompactUtilityLayoutThreshold = 1250;
constexpr int kUtilityButtonCount = 6;

int UtilityColumnsForInnerWidth(int innerWidth) {
    return innerWidth < kCompactUtilityLayoutThreshold
        ? 3
        : 6;
}

int UtilityRowsForInnerWidth(int innerWidth) {
    const int columns = UtilityColumnsForInnerWidth(innerWidth);
    return (kUtilityButtonCount + columns - 1) / columns;
}

void LayoutProject(ProjectPane& pane, int x, int y, int width, int height) {
    MoveWindow(pane.panel, x, y, width, height, TRUE);

    const int pad = 4;
    const int gap = 4;
    const int rowH = 25;
    const int rowGap = 2;
    const int inner = std::max(80, width - pad * 2);
    const int base = ProjectBase(pane.index);

    const int headerY = 2;
    const int renameW = std::min(100, inner / 4);
    const int nameW = std::max(70, inner * 27 / 100);
    MoveWindow(pane.nameEdit, pad, headerY, nameW, rowH, TRUE);
    MoveWindow(
        pane.renameButton,
        pad + nameW + gap,
        headerY,
        renameW,
        rowH,
        TRUE
    );
    const int summaryX =
        pad + nameW + gap + renameW + gap;
    MoveWindow(
        pane.browserStatus,
        summaryX,
        headerY,
        std::max(1, width - pad - summaryX),
        rowH,
        TRUE
    );

    const int actionY = headerY + rowH + rowGap;
    const int moreW = 30;
    const int available =
        std::max(4, inner - moreW - gap * 4);
    const int primaryIds[] = {
        PC_NEXT_ACTION,
        PC_NAVIGATE,
        PC_SAFE_RESUME,
        PC_HANDOFF
    };
    int bx = pad;
    for (int i = 0; i < 4; ++i) {
        const int w =
            i == 3
                ? pad + available + gap * 3 - bx
                : available / 4;
        MoveWindow(
            GetDlgItem(
                pane.panel,
                base + primaryIds[i]
            ),
            bx,
            actionY,
            w,
            30,
            TRUE
        );
        bx += w + gap;
    }
    MoveWindow(
        GetDlgItem(pane.panel, base + PC_MORE),
        width - pad - moreW,
        actionY,
        moreW,
        30,
        TRUE
    );

    const int utilityIds[] = {
        PC_NEW_CHAT,
        PC_TOOL_RECOVERY,
        PC_RELOAD,
        PC_OPEN_FOLDER,
        PC_BRIDGE_TEST,
        PC_CODEX_CHROME
    };
    HWND folderPick = GetDlgItem(
        pane.panel,
        base + PC_FOLDER_PICK
    );

    int browserTop = actionY + 36;

    if (pane.utilitiesVisible) {
        const int pickW =
            std::min(100, inner / 3);
        const int folderY = browserTop;
        MoveWindow(
            pane.folderEdit,
            pad,
            folderY,
            inner - pickW - gap,
            rowH,
            TRUE
        );
        MoveWindow(
            folderPick,
            width - pad - pickW,
            folderY,
            pickW,
            rowH,
            TRUE
        );
        ShowWindow(pane.folderEdit, SW_SHOW);
        ShowWindow(folderPick, SW_SHOW);

        const int utilY =
            folderY + rowH + rowGap;
        const int utilityColumns =
            UtilityColumnsForInnerWidth(inner);
        const int utilityRows =
            UtilityRowsForInnerWidth(inner);
        const int utilityButtonH = 28;
        const int availableUtility =
            std::max(
                utilityColumns,
                inner - gap * (utilityColumns - 1)
            );
        const int utilityButtonW =
            availableUtility / utilityColumns;
        for (int i = 0; i < kUtilityButtonCount; ++i) {
            const int row = i / utilityColumns;
            const int column = i % utilityColumns;
            const int ux =
                pad + column * (utilityButtonW + gap);
            const int uy =
                utilY + row * (utilityButtonH + rowGap);
            const int w =
                column == utilityColumns - 1
                    ? width - pad - ux
                    : utilityButtonW;
            HWND button = GetDlgItem(
                pane.panel,
                base + utilityIds[i]
            );
            MoveWindow(
                button,
                ux,
                uy,
                w,
                utilityButtonH,
                TRUE
            );
            ShowWindow(button, SW_SHOW);
        }

        const int taskY =
            utilY +
            utilityRows * utilityButtonH +
            utilityRows * rowGap;
        const int taskH = 108;
        MoveWindow(
            pane.taskEdit,
            pad,
            taskY,
            inner,
            taskH,
            TRUE
        );
        RECT format{
            6,
            4,
            std::max(7, inner - 6),
            taskH - 4
        };
        SendMessageW(
            pane.taskEdit,
            EM_SETRECTNP,
            0,
            reinterpret_cast<LPARAM>(&format)
        );
        ShowWindow(pane.taskEdit, SW_SHOW);
        browserTop = taskY + taskH + 4;
    } else {
        ShowWindow(pane.folderEdit, SW_HIDE);
        ShowWindow(folderPick, SW_HIDE);
        for (int id : utilityIds) {
            ShowWindow(
                GetDlgItem(pane.panel, base + id),
                SW_HIDE
            );
        }
        ShowWindow(pane.taskEdit, SW_HIDE);
    }

    UpdateTaskTooltipRect(pane);
    if (pane.controller) {
        RECT bounds{
            pad,
            browserTop,
            width - pad,
            std::max(browserTop + 1, height - pad)
        };
        pane.controller->put_Bounds(bounds);
        const bool visible =
            !g_showOverview &&
            pane.index < g_visibleProjectCount;
        pane.controller->put_IsVisible(
            visible ? TRUE : FALSE
        );
    }
}

void LayoutMain() {
    if (!g_main) return;
    RECT rc{};
    GetClientRect(g_main, &rc);
    int width = rc.right - rc.left;
    int height = rc.bottom - rc.top;

    MoveWindow(g_tabOverview, 8, 6, 94, 34, TRUE);
    MoveWindow(g_tabWork, 102, 6, 94, 34, TRUE);

    const int top = 40;
    const int contentH = std::max(100, height - top - 6);
    MoveWindow(g_overview, 6, top, std::max(100, width - 12), contentH, TRUE);
    MoveWindow(g_work, 6, top, std::max(100, width - 12), contentH, TRUE);

    SetWindowPos(
        g_tabOverview, HWND_TOP, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
    );
    SetWindowPos(
        g_tabWork, HWND_TOP, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
    );

    if (g_work) {
        RECT wr{};
        GetClientRect(g_work, &wr);
        const int ww = wr.right - wr.left;
        const int wh = wr.bottom - wr.top;
        const int outer = 3;
        const int gap = 4;
        const int paneH = std::max(100, wh - outer * 2);

        ShowWindow(g_projects[0].panel, SW_SHOW);
        if (g_visibleProjectCount <= 1) {
            ShowWindow(g_projects[1].panel, SW_HIDE);
            if (g_projects[1].controller) {
                g_projects[1].controller->put_IsVisible(FALSE);
            }
            const int singleW = std::max(100, ww - outer * 2);
            LayoutProject(g_projects[0], outer, outer, singleW, paneH);
        } else {
            ShowWindow(g_projects[1].panel, SW_SHOW);
            const int usableW = std::max(100, ww - outer * 2 - gap);
            const int leftW = usableW / 2;
            const int rightW = usableW - leftW;
            LayoutProject(g_projects[0], outer, outer, leftW, paneH);
            LayoutProject(
                g_projects[1],
                outer + leftW + gap,
                outer,
                rightW,
                paneH
            );
        }
    }
}

void ShowView(bool overview) {
    g_showOverview = overview;
    ShowWindow(g_overview, overview ? SW_SHOW : SW_HIDE);
    ShowWindow(g_work, overview ? SW_HIDE : SW_SHOW);
    for (int i = 0; i < static_cast<int>(g_projects.size()); ++i) {
        auto& pane = g_projects[i];
        if (!pane.controller) continue;
        const bool visible =
            !overview && i < g_visibleProjectCount;
        pane.controller->put_IsVisible(visible ? TRUE : FALSE);
    }

    SetWindowPos(
        g_tabOverview, HWND_TOP, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
    );
    SetWindowPos(
        g_tabWork, HWND_TOP, 0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
    );

    InvalidateRect(g_tabOverview, nullptr, TRUE);
    InvalidateRect(g_tabWork, nullptr, TRUE);
    InvalidateRect(g_main, nullptr, TRUE);
}

void LoadProject(ProjectPane& pane) {
    const std::wstring section = ProjectSection(pane.index);
    const std::wstring defaultName = pane.index == 0 ? L"프로젝트 A" : L"프로젝트 B";

    pane.projectId = IniRead(section.c_str(), L"ProjectId", L"");
    if (pane.projectId.empty()) pane.projectId = GenerateProjectId();
    pane.generation = std::max(1, ToInt(
        IniRead(section.c_str(), L"Generation", L"1"), 1
    ));

    std::wstring savedName = TrimText(IniRead(section.c_str(), L"Name", defaultName.c_str()));
    if (savedName.empty()) savedName = defaultName;
    pane.projectName = savedName;
    SetWindowTextW(pane.nameEdit, pane.projectName.c_str());

    SetWindowTextW(
        pane.folderEdit,
        IniRead(section.c_str(), L"Folder", L"").c_str()
    );
    SetWindowTextW(
        pane.taskEdit,
        UnescapeIniMultiline(IniRead(section.c_str(), L"Task", L"다음 작업 대기")).c_str()
    );

    const std::wstring savedChat = TrimText(
        IniRead(section.c_str(), L"Url", L"")
    );
    pane.linkedChatUrl = IsConcreteChatUrl(savedChat) ? savedChat : L"";
    pane.currentUrl = pane.linkedChatUrl;
    ArmCanonicalHandoffAlias(pane);

    pane.monitoring = true;
    pane.conversationLimitReached =
        !pane.linkedChatUrl.empty() &&
        IniRead(
            section.c_str(),
            L"ConversationLimitReached",
            L"0"
        ) == L"1";
    if (pane.conversationLimitReached) {
        pane.state = BrowserState::ConversationLimit;
        pane.previousState = BrowserState::ConversationLimit;
    }
    pane.sessionAnomalyCount = std::max(0, ToInt(
        IniRead(section.c_str(), L"SessionAnomalyCount", L"0"), 0
    ));
    pane.recoveryEpisodeSerial = std::max(0, ToInt(
        IniRead(section.c_str(), L"RecoveryEpisodeSerial", L"0"), 0
    ));
    pane.recoveryEpisodeOpen =
        IniRead(section.c_str(), L"RecoveryEpisodeOpen", L"0") == L"1";
    pane.recoveryHealthyEvidenceCount = std::max(0, ToInt(
        IniRead(section.c_str(), L"RecoveryHealthyEvidenceCount", L"0"), 0
    ));
    pane.lastRecoverySignature = IniRead(
        section.c_str(), L"LastRecoverySignature", L""
    );
    pane.lastAutoRecoverySignature = IniRead(
        section.c_str(), L"LastAutoRecoverySignature", L""
    );

    pane.handoffActive =
        IniRead(section.c_str(), L"HandoffActive", L"0") == L"1";
    pane.handoffId = IniRead(section.c_str(), L"HandoffId", L"");
    pane.handoffSourceUrl = IniRead(
        section.c_str(), L"HandoffSourceUrl", L""
    );
    pane.handoffCandidateUrl = IniRead(
        section.c_str(), L"HandoffCandidateUrl", L""
    );
    pane.handoffStarterSent =
        IniRead(section.c_str(), L"HandoffStarterSent", L"0") == L"1";
    pane.handoffSendIntentRecorded =
        IniRead(section.c_str(), L"HandoffSendIntentRecorded", L"0") == L"1";
    pane.handoffAutoStarterAttempted =
        IniRead(section.c_str(), L"HandoffAutoStarterAttempted", L"0") == L"1";
    pane.handoffReceiptConfirmed =
        IniRead(section.c_str(), L"HandoffReceiptConfirmed", L"0") == L"1";
    pane.handoffUncertain =
        IniRead(section.c_str(), L"HandoffUncertain", L"0") == L"1";
    pane.handoffBaselineUsers = ToInt(
        IniRead(section.c_str(), L"HandoffBaselineUsers", L"-1"), -1
    );
    pane.handoffBaselineTurns = ToInt(
        IniRead(section.c_str(), L"HandoffBaselineTurns", L"-1"), -1
    );
    if (pane.handoffBaselineTurns < 0 &&
        pane.handoffActive &&
        pane.handoffStarterSent &&
        IsConcreteChatUrl(pane.handoffCandidateUrl)) {
        pane.handoffBaselineTurns = 0;
    }
    pane.handoffStartedAt = 0;

    if (pane.handoffActive &&
        pane.handoffSendIntentRecorded &&
        !pane.handoffReceiptConfirmed) {
        pane.handoffUncertain = true;
        pane.handoffStatus = L"재시작 후 UNKNOWN_NO_REPLAY";
        WriteHandoffPackage(pane, L"RESTORED_AS_UNKNOWN_NO_REPLAY");
    }

    if (pane.handoffActive &&
        pane.handoffReceiptConfirmed &&
        IsConcreteChatUrl(pane.handoffCandidateUrl)) {
        CommitHandoff(pane);
    }

    pane.incidentActive =
        IniRead(section.c_str(), L"IncidentActive", L"0") == L"1";
    pane.incidentId = IniRead(
        section.c_str(), L"IncidentId", L""
    );
    pane.incidentTool = IniRead(
        section.c_str(), L"IncidentTool", L""
    );
    pane.incidentStatus = IniRead(
        section.c_str(), L"IncidentStatus", L""
    );
    pane.recoverySourceUrl = IniRead(
        section.c_str(), L"RecoverySourceUrl", L""
    );
    pane.recoveryChatUrl = IniRead(
        section.c_str(), L"RecoveryChatUrl", L""
    );
    pane.recoveryStarterSent =
        IniRead(section.c_str(), L"RecoveryStarterSent", L"0") == L"1";
    pane.recoverySendIntentRecorded =
        IniRead(
            section.c_str(),
            L"RecoverySendIntentRecorded",
            L"0"
        ) == L"1";
    pane.recoveryReceiptConfirmed =
        IniRead(
            section.c_str(),
            L"RecoveryReceiptConfirmed",
            L"0"
        ) == L"1";
    pane.recoveryUncertain =
        IniRead(
            section.c_str(),
            L"RecoveryUncertain",
            L"0"
        ) == L"1";
    pane.recoveryVerified =
        IniRead(
            section.c_str(),
            L"RecoveryVerified",
            L"0"
        ) == L"1";
    pane.recoveryContinueSent =
        IniRead(
            section.c_str(),
            L"RecoveryContinueSent",
            L"0"
        ) == L"1";
    pane.recoveryContinueSendIntentRecorded =
        IniRead(
            section.c_str(),
            L"RecoveryContinueSendIntentRecorded",
            L"0"
        ) == L"1";
    pane.recoveryContinueUncertain =
        IniRead(
            section.c_str(),
            L"RecoveryContinueUncertain",
            L"0"
        ) == L"1";
    pane.recoverySessionBaselineUsers = ToInt(
        IniRead(
            section.c_str(),
            L"RecoverySessionBaselineUsers",
            L"-1"
        ),
        -1
    );
    pane.recoveryContinueBaselineUsers = ToInt(
        IniRead(
            section.c_str(),
            L"RecoveryContinueBaselineUsers",
            L"-1"
        ),
        -1
    );
    pane.recoverySessionStartedAt = 0;
    pane.recoveryContinueStartedAt = 0;

    if (pane.incidentActive &&
        pane.recoverySendIntentRecorded &&
        !pane.recoveryReceiptConfirmed) {
        pane.recoveryUncertain = true;
        pane.incidentStatus =
            L"RESTARTED_UNKNOWN_NO_REPLAY";
        WriteIncidentPackage(
            pane,
            L"RESTORED_AS_UNKNOWN_NO_REPLAY"
        );
    }

    if (pane.incidentActive &&
        pane.recoveryContinueSendIntentRecorded) {
        pane.recoveryContinueUncertain = true;
        pane.incidentStatus =
            L"CONTINUE_RESTARTED_UNKNOWN_NO_REPLAY";
        WriteIncidentPackage(
            pane,
            L"CONTINUE_RESTORED_AS_UNKNOWN_NO_REPLAY"
        );
    }

    pane.nextActionSendIntentRecorded =
        IniRead(
            section.c_str(),
            L"NextActionSendIntentRecorded",
            L"0"
        ) == L"1";
    pane.nextActionUncertain =
        IniRead(
            section.c_str(),
            L"NextActionUncertain",
            L"0"
        ) == L"1";
    pane.nextActionBaselineUsers = ToInt(
        IniRead(
            section.c_str(),
            L"NextActionBaselineUsers",
            L"-1"
        ),
        -1
    );
    pane.lastNextActionSignature = IniRead(
        section.c_str(),
        L"LastNextActionSignature",
        L""
    );
    pane.pendingNextActionSignature = IniRead(
        section.c_str(),
        L"PendingNextActionSignature",
        L""
    );
    pane.lastNextActionKey = IniRead(section.c_str(), L"LastNextActionKey", L"");
    pane.pendingNextActionKey = IniRead(section.c_str(), L"PendingNextActionKey", L"");
    pane.nextActionStatus = IniRead(
        section.c_str(),
        L"NextActionStatus",
        L""
    );
    pane.nextActionPending = false;
    pane.nextActionStartedAt = 0;

    if (pane.nextActionSendIntentRecorded) {
        pane.nextActionUncertain = true;
        pane.nextActionStatus =
            L"RESTARTED_UNKNOWN_NO_REPLAY";
    }

    ReconcileProjectDurableState(pane);
    UpdateBridgeStatus(pane);
    SaveProject(pane);
    SetBrowserStatus(pane);
}


// Reconstructed memo preview: a non-activating, scrollable native popup.
// Full dynamic text is retained; the old 8192-character tooltip buffer is not rendered.
void HideTaskPreview(ProjectPane& pane) {
    if (pane.taskTooltip) { KillTimer(pane.taskTooltip, 1); ShowWindow(pane.taskTooltip, SW_HIDE); }
    pane.taskTooltipVisible = false;
}

LRESULT CALLBACK MemoPreviewProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* pane = reinterpret_cast<ProjectPane*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
    if(msg==WM_NCCREATE){
        pane=static_cast<ProjectPane*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        SetWindowLongPtrW(hwnd,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(pane));
    }
    switch(msg){
    case WM_CREATE: {
        HWND edit=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_VISIBLE|WS_VSCROLL|
            ES_MULTILINE|ES_READONLY|ES_AUTOVSCROLL,8,8,300,100,hwnd,
            reinterpret_cast<HMENU>(1),g_instance,nullptr);
        SendMessageW(edit,EM_SETLIMITTEXT,1048576,0);SetFont(edit);return 0;
    }
    case WM_SIZE:
        MoveWindow(GetDlgItem(hwnd,1),8,8,std::max(1,static_cast<int>(LOWORD(lp))-16),
                   std::max(1,static_cast<int>(HIWORD(lp))-16),TRUE);return 0;
    case WM_MOUSEACTIVATE:return MA_NOACTIVATE;
    case WM_TIMER: {
        if(!pane)return 0;
        POINT cursor{};GetCursorPos(&cursor);RECT edit{},popup{};
        GetWindowRect(pane->taskEdit,&edit);GetWindowRect(hwnd,&popup);
        if(!IsWindowVisible(pane->taskEdit)||
           (!PtInRect(&edit,cursor)&&!PtInRect(&popup,cursor)))HideTaskPreview(*pane);
        return 0;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC:
        SetTextColor(reinterpret_cast<HDC>(wp),g_text);
        SetBkColor(reinterpret_cast<HDC>(wp),g_edit);
        return reinterpret_cast<LRESULT>(g_editBrush);
    case WM_CLOSE:if(pane)HideTaskPreview(*pane);return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}

void RefreshTaskTooltipText(ProjectPane& pane) {
    pane.taskTooltipText=GetText(pane.taskEdit);
    if(pane.taskTooltipText.empty())pane.taskTooltipText=L"작업 메모가 비어 있습니다.";
    if(pane.taskTooltip){
        HWND edit=GetDlgItem(pane.taskTooltip,1);
        if(edit&&GetText(edit)!=pane.taskTooltipText)SetWindowTextW(edit,pane.taskTooltipText.c_str());
    }
}

void ShowTaskPreview(ProjectPane& pane) {
    if(!pane.taskTooltip||!pane.taskEdit||!IsWindowVisible(pane.taskEdit))return;
    RefreshTaskTooltipText(pane);
    RECT task{};GetWindowRect(pane.taskEdit,&task);
    MONITORINFO monitor{sizeof(monitor)};
    GetMonitorInfoW(MonitorFromWindow(pane.taskEdit,MONITOR_DEFAULTTONEAREST),&monitor);
    const RECT work=monitor.rcWork;
    const int width=std::max(100,std::min(720,static_cast<int>(work.right-work.left)-20));
    RECT measured{0,0,width-40,0};HDC dc=GetDC(pane.taskTooltip);
    if(dc){HGDIOBJ old=SelectObject(dc,g_font);
        DrawTextW(dc,pane.taskTooltipText.c_str(),-1,&measured,DT_CALCRECT|DT_WORDBREAK|DT_NOPREFIX);
        SelectObject(dc,old);ReleaseDC(pane.taskTooltip,dc);}
    const int height=std::clamp(static_cast<int>(measured.bottom)+24,90,
        std::max(90,std::min(600,static_cast<int>(work.bottom-work.top)-30)));
    const int x=std::clamp(static_cast<int>(task.left),static_cast<int>(work.left),std::max(static_cast<int>(work.left),static_cast<int>(work.right)-width));
    int y=static_cast<int>(task.bottom)+4;
    if(y+height>work.bottom)y=static_cast<int>(task.top)-height-4;
    y=std::max(y,static_cast<int>(work.top));
    SetWindowPos(pane.taskTooltip,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE|SWP_SHOWWINDOW);
    SetTimer(pane.taskTooltip,1,125,nullptr);pane.taskTooltipVisible=true;
}

LRESULT CALLBACK TaskEditProc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR data) {
    auto* pane=reinterpret_cast<ProjectPane*>(data);
    if(pane){
        if(msg==WM_MOUSEMOVE){
            TRACKMOUSEEVENT track{sizeof(track),TME_LEAVE,hwnd,0};TrackMouseEvent(&track);
            ShowTaskPreview(*pane);
        }else if(msg==WM_MOUSELEAVE){
            if(pane->taskTooltip)SetTimer(pane->taskTooltip,1,125,nullptr);
        }else if(msg==WM_NCDESTROY){
            HideTaskPreview(*pane);RemoveWindowSubclass(hwnd,TaskEditProc,1);
        }
    }
    return DefSubclassProc(hwnd,msg,wp,lp);
}
void UpdateTaskTooltipRect(ProjectPane& pane) {
    RefreshTaskTooltipText(pane);
    if(!pane.taskEdit||!IsWindowVisible(pane.taskEdit))HideTaskPreview(pane);
}
void CreateTaskTooltip(ProjectPane& pane) {
    WNDCLASSW wc{};wc.lpfnWndProc=MemoPreviewProc;wc.hInstance=g_instance;
    wc.lpszClassName=L"WebCoderFullMemoPreview";wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    wc.hbrBackground=g_editBrush;RegisterClassW(&wc);
    pane.taskTooltip=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,
        wc.lpszClassName,L"전체 작업 메모",WS_POPUP|WS_BORDER,0,0,500,150,g_main,nullptr,g_instance,&pane);
    if(pane.taskEdit)SetWindowSubclass(pane.taskEdit,TaskEditProc,1,reinterpret_cast<DWORD_PTR>(&pane));
    RefreshTaskTooltipText(pane);
}

void CreateProjectPane(int index) {
    auto& pane = g_projects[index];
    pane.index = index;

    pane.panel = MakeControl(
        L"STATIC", L"", WS_CLIPCHILDREN, g_work
    );
    EnableContainerForwarding(pane.panel);

    pane.nameEdit = MakeControl(
        L"EDIT", L"", ES_AUTOHSCROLL | ES_READONLY | WS_BORDER,
        pane.panel, ProjectBase(index) + PC_NAME
    );
    SetBold(pane.nameEdit);

    pane.renameButton = MakeControl(
        L"BUTTON", L"이름 변경", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_RENAME
    );

    pane.browserStatus = MakeControl(
        L"STATIC", L"현재 상태 확인 중",
        SS_LEFT | SS_ENDELLIPSIS, pane.panel
    );

    pane.folderEdit = MakeControl(
        L"EDIT", L"", ES_AUTOHSCROLL | WS_BORDER,
        pane.panel, ProjectBase(index) + PC_FOLDER
    );
    SendMessageW(
        pane.folderEdit, EM_SETCUEBANNER, TRUE,
        reinterpret_cast<LPARAM>(L"프로젝트 폴더")
    );
    HWND folderPickButton = MakeControl(
        L"BUTTON", L"폴더 선택", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_FOLDER_PICK
    );
    ShowWindow(pane.folderEdit, SW_HIDE);
    ShowWindow(folderPickButton, SW_HIDE);

    pane.taskEdit = MakeControl(
        L"EDIT", L"",
        ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_BORDER,
        pane.panel, ProjectBase(index) + PC_TASK
    );
    SendMessageW(
        pane.taskEdit, EM_SETCUEBANNER, TRUE,
        reinterpret_cast<LPARAM>(L"작업 메모")
    );
    ShowWindow(pane.taskEdit, SW_HIDE);

    pane.nextActionButton = MakeControl(
        L"BUTTON", L"다음 작업", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_NEXT_ACTION
    );
    pane.chatOpenButton = MakeControl(
        L"BUTTON", L"Chat 열기", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_NAVIGATE
    );
    pane.safeResumeButton = MakeControl(
        L"BUTTON", L"안전 재개", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_SAFE_RESUME
    );
    pane.handoffButton = MakeControl(
        L"BUTTON", L"세션 인계", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_HANDOFF
    );
    HWND newChatButton = MakeControl(
        L"BUTTON", L"새 대화", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_NEW_CHAT
    );
    MakeControl(
        L"BUTTON", L"▼", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_MORE
    );

    HWND reloadButton = MakeControl(
        L"BUTTON", L"새로고침", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_RELOAD
    );
    HWND openFolderButton = MakeControl(
        L"BUTTON", L"폴더 열기", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_OPEN_FOLDER
    );
    pane.bridgeButton = MakeControl(
        L"BUTTON", L"Bridge 점검", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_BRIDGE_TEST
    );
    pane.toolRecoveryButton = MakeControl(
        L"BUTTON", L"도구 복구", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_TOOL_RECOVERY
    );
    HWND codexChromeButton = MakeControl(
        L"BUTTON", L"Codex Chrome", BS_PUSHBUTTON,
        pane.panel, ProjectBase(index) + PC_CODEX_CHROME
    );
    ShowWindow(newChatButton, SW_HIDE);
    ShowWindow(reloadButton, SW_HIDE);
    ShowWindow(openFolderButton, SW_HIDE);
    ShowWindow(pane.bridgeButton, SW_HIDE);
    ShowWindow(pane.toolRecoveryButton, SW_HIDE);
    ShowWindow(codexChromeButton, SW_HIDE);

    LoadProject(pane);
    RefreshUserFacingTaskMemo(pane);
    CreateTaskTooltip(pane);
}

int ReadVisibleProjectCount() {
    return std::clamp(
        ToInt(
            IniRead(L"General", L"ProjectCount", L"2"),
            2
        ),
        1,
        2
    );
}

void RefreshProjectCountControls() {
    if (g_projectCountLabel) {
        const std::wstring label =
            L"프로젝트 표시: " +
            std::to_wstring(g_visibleProjectCount) + L"개";
        SetWindowTextW(g_projectCountLabel, label.c_str());
    }
    if (g_projectCountOneButton) {
        SetWindowTextW(
            g_projectCountOneButton,
            g_visibleProjectCount == 1 ? L"[1개]" : L"1개"
        );
    }
    if (g_projectCountTwoButton) {
        SetWindowTextW(
            g_projectCountTwoButton,
            g_visibleProjectCount == 2 ? L"[2개]" : L"2개"
        );
    }
}

void RefreshAutoRecoveryControl() {
    if (!g_autoRecoveryButton) return;
    SetWindowTextW(
        g_autoRecoveryButton,
        g_autoSafeRecovery
            ? L"자동 안전복구: 켬"
            : L"자동 안전복구: 끔"
    );
}

void RefreshToolFolderControl() {
    if (!g_toolFolderButton) return;
    std::wstring label = g_toolFolderBusy
        ? L"도구 접기: 적용 중"
        : !g_toolFolderSupported
            ? L"도구 접기: 준비 중"
            : g_toolFolderDesired
                ? L"도구 접기: 켬"
                : L"도구 접기: 끔";
    if (g_toolFolderNeedsReload && !g_toolFolderBusy) {
        label += L"*";
    }
    if (g_toolFolderStatus.find(L"실패") != std::wstring::npos) {
        label = L"도구 접기: 오류";
    }
    SetWindowTextW(g_toolFolderButton, label.c_str());
    EnableWindow(
        g_toolFolderButton,
        (g_toolFolderSupported && !g_toolFolderBusy) ? TRUE : FALSE
    );
}

bool ProjectHasLiveTransaction(const ProjectPane& pane) {
    return
        pane.nextActionPending ||
        pane.recoveryPending ||
        pane.handoffSendPending ||
        pane.recoverySendPending ||
        pane.recoveryContinueSendPending ||
        pane.handoffActive ||
        pane.incidentActive;
}

bool SetVisibleProjectCount(int requested, bool persist) {
    const int count = requested <= 1 ? 1 : 2;
    if (count == g_visibleProjectCount) {
        if (persist) {
            IniWrite(
                L"General",
                L"ProjectCount",
                std::to_wstring(count)
            );
        }
        RefreshProjectCountControls();
        return true;
    }

    auto& second = g_projects[1];
    if (count == 1 && ProjectHasLiveTransaction(second)) {
        MessageBoxW(
            g_main,
            L"Project2에 진행 중인 transaction/Recovery/Handoff가 있어 지금 숨길 수 없습니다. 상태가 확정된 뒤 다시 시도하세요.",
            L"프로젝트 표시 개수",
            MB_OK | MB_ICONWARNING
        );
        return false;
    }

    if (count == 1) {
        SaveProject(second);
        HideTaskPreview(second);
        if (second.controller) {
            second.controller->put_IsVisible(FALSE);
            second.controller->Close();
        }
        second.webview.Reset();
        second.controller.Reset();
        second.inspectPending = false;
        second.browserProcessFailed = false;
    }

    g_visibleProjectCount = count;
    if (persist) {
        IniWrite(
            L"General",
            L"ProjectCount",
            std::to_wstring(g_visibleProjectCount)
        );
    }

    if (second.panel) {
        ShowWindow(
            second.panel,
            g_visibleProjectCount == 2 ? SW_SHOW : SW_HIDE
        );
    }

    if (g_visibleProjectCount == 2 &&
        g_environment &&
        !second.controller &&
        !second.webview) {
        SetupWebView(1);
    }

    RefreshProjectCountControls();
    LayoutMain();
    RefreshOverview();
    return true;
}

void CreateOverview() {
    HWND title = MakeControl(L"STATIC", L"개요 · Tool Doctor", SS_LEFT, g_overview);
    SetBold(title);
    MoveWindow(title, 24, 20, 360, 30, TRUE);
    HWND refresh = MakeControl(L"BUTTON", L"전체 점검", BS_PUSHBUTTON, g_overview, ID_OVERVIEW_REFRESH);
    MoveWindow(refresh, 400, 16, 110, 34, TRUE);
    HWND repairs = MakeControl(L"BUTTON", L"복구 폴더", BS_PUSHBUTTON, g_overview, ID_OVERVIEW_REPAIRS);
    MoveWindow(repairs, 516, 16, 110, 34, TRUE);

    g_projectCountLabel = MakeControl(
        L"STATIC", L"프로젝트 표시: 2개", SS_LEFT,
        g_overview
    );
    MoveWindow(g_projectCountLabel, 650, 21, 130, 28, TRUE);
    g_projectCountOneButton = MakeControl(
        L"BUTTON", L"1개", BS_PUSHBUTTON,
        g_overview, ID_PROJECT_COUNT_ONE
    );
    MoveWindow(g_projectCountOneButton, 784, 16, 74, 34, TRUE);
    g_projectCountTwoButton = MakeControl(
        L"BUTTON", L"[2개]", BS_PUSHBUTTON,
        g_overview, ID_PROJECT_COUNT_TWO
    );
    MoveWindow(g_projectCountTwoButton, 864, 16, 74, 34, TRUE);
    RefreshProjectCountControls();

    g_autoRecoveryButton = MakeControl(
        L"BUTTON", L"자동 안전복구: 켬", BS_PUSHBUTTON,
        g_overview, ID_AUTO_RECOVERY_TOGGLE
    );
    MoveWindow(g_autoRecoveryButton, 944, 16, 156, 34, TRUE);
    RefreshAutoRecoveryControl();

    g_toolFolderButton = MakeControl(
        L"BUTTON", L"도구 접기: 끔", BS_PUSHBUTTON,
        g_overview, ID_TOOL_FOLDER_TOGGLE
    );
    MoveWindow(g_toolFolderButton, 1106, 16, 150, 34, TRUE);
    RefreshToolFolderControl();

    const wchar_t* names[] = {
        L"Embedded Browser",
        L"Project Bridge",
        L"AgentDock (AD)",
        L"DevSpace (DS)",
        L"Desktop Commander (DC)",
        L"C: 디스크",
        L"Codex로 넘기기"
    };
    const int ids[] = {
        ID_REPAIR_BROWSER, ID_BRIDGE_INFO, ID_REPAIR_AD,
        ID_REPAIR_DS, ID_REPAIR_DC, ID_REPAIR_DISK,
        ID_CODEX_HELP
    };
    const wchar_t* actions[] = {
        L"정보", L"정보", L"진단", L"진단",
        L"정보", L"열기", L"도움말"
    };

    for (int i = 0; i < 7; ++i) {
        int y = 70 + i * 68;
        g_tools[i].name = MakeControl(L"STATIC", names[i], SS_LEFT, g_overview);
        SetBold(g_tools[i].name);
        MoveWindow(g_tools[i].name, 24, y, 240, 26, TRUE);
        g_tools[i].status = MakeControl(L"STATIC", L"점검 대기", SS_LEFT, g_overview);
        MoveWindow(g_tools[i].status, 280, y, 520, 26, TRUE);
        g_tools[i].action = MakeControl(L"BUTTON", actions[i], BS_PUSHBUTTON, g_overview, ids[i]);
        MoveWindow(g_tools[i].action, 820, y - 4, 90, 32, TRUE);
    }

    HWND note = MakeControl(
        L"STATIC",
        L"v0.8.40 · ChatGPT Tool Folder ON/OFF · Durable State Policy · WebView2 Extension",
        SS_LEFT,
        g_overview
    );
    MoveWindow(note, 24, 555, 1200, 28, TRUE);
}

std::wstring RestoredProjectUrl(const ProjectPane& pane) {
    if (pane.incidentActive &&
        !pane.recoveryVerified &&
        IsConcreteChatUrl(pane.recoveryChatUrl)) {
        return pane.recoveryChatUrl;
    }
    if (pane.handoffActive) {
        return IsConcreteChatUrl(pane.handoffCandidateUrl)
            ? pane.handoffCandidateUrl
            : L"https://chatgpt.com/";
    }
    return IsConcreteChatUrl(pane.linkedChatUrl)
        ? pane.linkedChatUrl
        : L"https://chatgpt.com/";
}

std::wstring ChromeExecutablePath() {
    const wchar_t* appPathKey =
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\chrome.exe";

    auto fromRegistry = [appPathKey](HKEY root) -> std::wstring {
        wchar_t path[32768]{};
        DWORD bytes = sizeof(path);
        if (RegGetValueW(
                root,
                appPathKey,
                nullptr,
                RRF_RT_REG_SZ,
                nullptr,
                path,
                &bytes
            ) == ERROR_SUCCESS &&
            path[0] != L'\0' &&
            GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) {
            return path;
        }
        return {};
    };

    std::wstring path = fromRegistry(HKEY_CURRENT_USER);
    if (!path.empty()) return path;
    path = fromRegistry(HKEY_LOCAL_MACHINE);
    if (!path.empty()) return path;

    const wchar_t* fixedCandidates[] = {
        L"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe",
        L"C:\\Program Files (x86)\\Google\\Chrome\\Application\\chrome.exe"
    };
    for (const auto* candidate : fixedCandidates) {
        if (GetFileAttributesW(candidate) != INVALID_FILE_ATTRIBUTES) {
            return candidate;
        }
    }

    wchar_t localAppData[32768]{};
    const DWORD length = GetEnvironmentVariableW(
        L"LOCALAPPDATA",
        localAppData,
        static_cast<DWORD>(std::size(localAppData))
    );
    if (length > 0 && length < std::size(localAppData)) {
        std::filesystem::path localCandidate =
            std::filesystem::path(localAppData) /
            L"Google" / L"Chrome" / L"Application" / L"chrome.exe";
        if (std::filesystem::exists(localCandidate)) {
            return localCandidate.wstring();
        }
    }
    return {};
}

std::wstring CodexChromeTargetUrl(const ProjectPane& pane) {
    if (IsConcreteChatUrl(pane.currentUrl)) {
        return pane.currentUrl;
    }

    const std::wstring restored = RestoredProjectUrl(pane);
    if (IsConcreteChatUrl(restored)) {
        return restored;
    }

    if (IsConcreteChatUrl(pane.linkedChatUrl)) {
        return pane.linkedChatUrl;
    }
    return {};
}

void OpenProjectChatForCodex(ProjectPane& pane) {
    const std::wstring target = CodexChromeTargetUrl(pane);
    if (target.empty()) {
        MessageBoxW(
            g_main,
            L"일반 Chrome으로 내보낼 concrete Chat URL이 없습니다. 먼저 이 프로젝트의 MAIN Chat을 연결하세요.",
            L"Codex Chrome",
            MB_OK | MB_ICONINFORMATION
        );
        return;
    }

    const std::wstring chrome = ChromeExecutablePath();
    if (!chrome.empty()) {
        const std::wstring args =
            L"--new-window \"" + target + L"\"";
        const HINSTANCE launched = ShellExecuteW(
            g_main,
            L"open",
            chrome.c_str(),
            args.c_str(),
            nullptr,
            SW_SHOWNORMAL
        );
        if (reinterpret_cast<INT_PTR>(launched) > 32) {
            return;
        }
    }

    const HINSTANCE fallback = ShellExecuteW(
        g_main,
        L"open",
        target.c_str(),
        nullptr,
        nullptr,
        SW_SHOWNORMAL
    );
    if (reinterpret_cast<INT_PTR>(fallback) <= 32) {
        MessageBoxW(
            g_main,
            L"Chrome/기본 브라우저에서 Chat을 열지 못했습니다.",
            L"Codex Chrome",
            MB_OK | MB_ICONWARNING
        );
    }
}

std::filesystem::path ToolFolderPackagePath() {
    return std::filesystem::path(g_appDir) /
        L"extensions" / L"chatgpt-tool-folder-v0.5.0";
}

bool ToolFolderPackageReady() {
    const auto dir = ToolFolderPackagePath();
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec) || ec) {
        return false;
    }
    const wchar_t* required[] = {
        L"manifest.json", L"content.js", L"content.css",
        L"patterns.js", L"inject-main.js", L"popup.html",
        L"popup.js"
    };
    for (const auto* file : required) {
        ec.clear();
        if (!std::filesystem::is_regular_file(dir / file, ec) || ec) {
            return false;
        }
    }
    return true;
}

void ToolFolderUpdateUi() {
    RefreshToolFolderControl();
    RefreshOverview();
}

void ToolFolderFail(
    const std::wstring& reason,
    bool revertPreference
) {
    g_toolFolderBusy = false;
    g_toolFolderStatus = reason;
    if (revertPreference) {
        g_toolFolderDesired = false;
        IniWrite(L"General", L"ToolFolderEnabled", L"0");
    }
    ToolFolderUpdateUi();
}

void ApplyToolFolderSetting() {
    if (!g_toolFolderSupported ||
        !g_toolFolderProfile ||
        g_toolFolderBusy) {
        return;
    }

    if (!g_toolFolderExtension) {
        if (!g_toolFolderDesired) {
            g_toolFolderStatus = L"꺼짐 (미설치)";
            ToolFolderUpdateUi();
            return;
        }
        if (!ToolFolderPackageReady()) {
            ToolFolderFail(L"확장 복사본 없음 · 적용 중단", true);
            return;
        }

        g_toolFolderBusy = true;
        g_toolFolderStatus = L"설치 중";
        ToolFolderUpdateUi();
        const std::wstring folder = ToolFolderPackagePath().wstring();
        const HRESULT hr = g_toolFolderProfile->AddBrowserExtension(
            folder.c_str(),
            Callback<
                ICoreWebView2ProfileAddBrowserExtensionCompletedHandler
            >(
                [](HRESULT result, ICoreWebView2BrowserExtension* extension)
                    -> HRESULT {
                    if (FAILED(result) || !extension) {
                        ToolFolderFail(L"WebView2 확장 설치 실패", true);
                        return S_OK;
                    }
                    g_toolFolderExtension = extension;
                    g_toolFolderNeedsReload = true;
                    LPWSTR id = nullptr;
                    if (SUCCEEDED(extension->get_Id(&id)) && id) {
                        g_toolFolderExtensionId = id;
                        CoTaskMemFree(id);
                        IniWrite(
                            L"General",
                            L"ToolFolderExtensionId",
                            g_toolFolderExtensionId
                        );
                    }
                    g_toolFolderBusy = false;
                    ApplyToolFolderSetting();
                    return S_OK;
                }
            ).Get()
        );
        if (FAILED(hr)) {
            ToolFolderFail(L"WebView2 확장 설치 요청 실패", true);
        }
        return;
    }

    BOOL actual = FALSE;
    if (FAILED(g_toolFolderExtension->get_IsEnabled(&actual))) {
        ToolFolderFail(L"확장 상태 확인 실패", false);
        return;
    }
    const BOOL wanted = g_toolFolderDesired ? TRUE : FALSE;
    if (actual == wanted) {
        g_toolFolderStatus = g_toolFolderDesired
            ? L"켜짐 · 현재 Chat 새로고침 후 적용"
            : L"꺼짐";
        ToolFolderUpdateUi();
        return;
    }

    g_toolFolderBusy = true;
    g_toolFolderStatus = wanted ? L"활성화 중" : L"비활성화 중";
    ToolFolderUpdateUi();
    const HRESULT hr = g_toolFolderExtension->Enable(
        wanted,
        Callback<ICoreWebView2BrowserExtensionEnableCompletedHandler>(
            [wanted](HRESULT result) -> HRESULT {
                BOOL nowEnabled = FALSE;
                const bool verified =
                    SUCCEEDED(result) &&
                    g_toolFolderExtension &&
                    SUCCEEDED(g_toolFolderExtension->get_IsEnabled(
                        &nowEnabled
                    )) &&
                    nowEnabled == wanted;
                if (!verified) {
                    ToolFolderFail(
                        L"확장 상태 적용 확인 실패",
                        false
                    );
                    return S_OK;
                }
                g_toolFolderBusy = false;
                g_toolFolderNeedsReload = true;
                g_toolFolderStatus = wanted
                    ? L"켜짐 · Chat 새로고침 후 적용"
                    : L"꺼짐 · Chat 새로고침 후 완전 해제";
                ToolFolderUpdateUi();
                return S_OK;
            }
        ).Get()
    );
    if (FAILED(hr)) {
        ToolFolderFail(L"확장 ON/OFF 요청 실패", false);
    }
}

void StartToolFolderIntegration(
    ICoreWebView2* webview
) {
    if (g_toolFolderProfile || g_toolFolderBusy || !webview) {
        return;
    }

    ComPtr<ICoreWebView2_13> view13;
    ComPtr<ICoreWebView2Profile> profile;
    ComPtr<ICoreWebView2Profile7> profile7;
    if (FAILED(webview->QueryInterface(IID_PPV_ARGS(&view13))) ||
        FAILED(view13->get_Profile(&profile)) ||
        FAILED(profile.As(&profile7))) {
        g_toolFolderSupported = false;
        g_toolFolderStatus = L"이 WebView2 환경에서 확장 미지원";
        ToolFolderUpdateUi();
        return;
    }

    g_toolFolderProfile = profile7;
    g_toolFolderSupported = true;
    g_toolFolderBusy = true;
    g_toolFolderStatus = L"확장 프로필 확인 중";
    ToolFolderUpdateUi();
    const HRESULT hr = profile7->GetBrowserExtensions(
        Callback<
            ICoreWebView2ProfileGetBrowserExtensionsCompletedHandler
        >(
            [](HRESULT result, ICoreWebView2BrowserExtensionList* list)
                -> HRESULT {
                if (FAILED(result) || !list) {
                    ToolFolderFail(L"프로필 확장 목록 확인 실패", false);
                    return S_OK;
                }

                UINT32 count = 0;
                if (FAILED(list->get_Count(&count))) {
                    ToolFolderFail(L"프로필 확장 개수 확인 실패", false);
                    return S_OK;
                }
                ComPtr<ICoreWebView2BrowserExtension> fallback;
                for (UINT32 index = 0; index < count; ++index) {
                    ComPtr<ICoreWebView2BrowserExtension> extension;
                    if (FAILED(list->GetValueAtIndex(
                            index,
                            &extension
                        )) || !extension) {
                        continue;
                    }
                    LPWSTR rawId = nullptr;
                    LPWSTR rawName = nullptr;
                    const bool idOk =
                        SUCCEEDED(extension->get_Id(&rawId)) && rawId;
                    const bool nameOk =
                        SUCCEEDED(extension->get_Name(&rawName)) && rawName;
                    const std::wstring id = idOk ? rawId : L"";
                    const std::wstring name = nameOk ? rawName : L"";
                    if (rawId) CoTaskMemFree(rawId);
                    if (rawName) CoTaskMemFree(rawName);
                    if (!g_toolFolderExtensionId.empty() &&
                        id == g_toolFolderExtensionId) {
                        g_toolFolderExtension = extension;
                        break;
                    }
                    if (name == L"ChatGPT Tool Folder" && !fallback) {
                        fallback = extension;
                    }
                }
                if (!g_toolFolderExtension && fallback) {
                    g_toolFolderExtension = fallback;
                    LPWSTR rawId = nullptr;
                    if (SUCCEEDED(fallback->get_Id(&rawId)) && rawId) {
                        g_toolFolderExtensionId = rawId;
                        CoTaskMemFree(rawId);
                        IniWrite(
                            L"General",
                            L"ToolFolderExtensionId",
                            g_toolFolderExtensionId
                        );
                    }
                }
                g_toolFolderBusy = false;
                ApplyToolFolderSetting();
                return S_OK;
            }
        ).Get()
    );
    if (FAILED(hr)) {
        ToolFolderFail(L"프로필 확장 조회 요청 실패", false);
    }
}

void SetupWebView(int index) {
    if (index < 0 ||
        index >= static_cast<int>(g_projects.size()) ||
        index >= g_visibleProjectCount) {
        return;
    }
    auto& pane = g_projects[index];
    if (!g_environment || !pane.panel || pane.controller || pane.webview || pane.webviewCreating) return;
    pane.webviewCreating = true;

    const HRESULT createHr = g_environment->CreateCoreWebView2Controller(
        pane.panel,
        Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [index](HRESULT result, ICoreWebView2Controller* controller) -> HRESULT {
                auto& target = g_projects[index];
                target.webviewCreating = false;
                if (index >= g_visibleProjectCount) {
                    if (controller) controller->Close();
                    return S_OK;
                }
                if (FAILED(result) || !controller) {
                    target.statusDetail = L"WebView2 controller 생성 실패";
                    SetBrowserStatus(target);
                    return S_OK;
                }
                target.controller = controller;
                target.controller->get_CoreWebView2(&target.webview);
                if (index == 0 && target.webview) {
                    StartToolFolderIntegration(target.webview.Get());
                }

                ComPtr<ICoreWebView2Settings> settings;
                if (target.webview && SUCCEEDED(target.webview->get_Settings(&settings)) && settings) {
                    settings->put_AreDefaultContextMenusEnabled(TRUE);
                    settings->put_AreDevToolsEnabled(TRUE);
                    settings->put_IsWebMessageEnabled(TRUE);
                    settings->put_IsStatusBarEnabled(FALSE);
                }


                EventRegistrationToken webMessageToken{};
                target.webview->add_WebMessageReceived(
                    Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                        [index](
                            ICoreWebView2*,
                            ICoreWebView2WebMessageReceivedEventArgs* args
                        ) -> HRESULT {
                            if (!args) return S_OK;

                            LPWSTR raw = nullptr;
                            if (FAILED(
                                    args->TryGetWebMessageAsString(
                                        &raw
                                    )
                                ) ||
                                !raw) {
                                return S_OK;
                            }

                            const std::wstring message(raw);
                            CoTaskMemFree(raw);

                            auto& p = g_projects[index];

                            if (message == L"STATE_DIRTY" ||
                                message == L"CONVERSATION_LIMIT" ||
                                message.rfind(
                                    L"STREAM_ERROR|",
                                    0
                                ) == 0) {
                                InspectProject(p);
                            }
                            return S_OK;
                        }).Get(),
                    &webMessageToken
                );

                EventRegistrationToken navigationToken{};
                target.webview->add_NavigationCompleted(
                    Callback<ICoreWebView2NavigationCompletedEventHandler>(
                        [index](ICoreWebView2* sender, ICoreWebView2NavigationCompletedEventArgs* args) -> HRESULT {
                            auto& p = g_projects[index];
                            LPWSTR source = nullptr;
                            if (sender && SUCCEEDED(sender->get_Source(&source)) && source) {
                                RememberConversation(p, source);
                                CoTaskMemFree(source);
                            }

                            BOOL success = FALSE;
                            if (args) args->get_IsSuccess(&success);
                            if (!success) {
                                p.state =
                                    NormalizeObservedStateForGeneration(
                                        p,
                                        p.currentUrl,
                                        BrowserState::LoadError
                                    );
                                p.statusDetail =
                                    p.state ==
                                        BrowserState::ConversationLimit
                                        ? L"Chat 대화 한도 도달 · 세션 인계 필요"
                                        : L"탐색 실패 · 자동 재시도 안 함";
                                SetBrowserStatus(p);
                                return S_OK;
                            }

                            p.browserProcessFailed = false;
                            p.statusDetail = L"페이지 로드 완료";
                            if (index == 0 &&
                                g_toolFolderNeedsReload &&
                                !g_toolFolderBusy) {
                                g_toolFolderNeedsReload = false;
                                g_toolFolderStatus =
                                    g_toolFolderDesired ? L"켜짐" : L"꺼짐";
                                ToolFolderUpdateUi();
                            }
                            SetBrowserStatus(p);

                            if (p.webview) {
                                const std::wstring watchScript =
                                    StreamWatchScript();
                                p.webview->ExecuteScript(
                                    watchScript.c_str(),
                                    nullptr
                                );
                            }

                            InspectProject(p);
                            return S_OK;
                        }).Get(),
                    &navigationToken
                );

                EventRegistrationToken sourceToken{};
                target.webview->add_SourceChanged(
                    Callback<ICoreWebView2SourceChangedEventHandler>(
                        [index](ICoreWebView2* sender, ICoreWebView2SourceChangedEventArgs*) -> HRESULT {
                            auto& p = g_projects[index];
                            LPWSTR source = nullptr;
                            if (sender && SUCCEEDED(sender->get_Source(&source)) && source) {
                                RememberConversation(p, source);
                                CoTaskMemFree(source);
                                SetBrowserStatus(p);
                            }
                            return S_OK;
                        }).Get(),
                    &sourceToken
                );

                EventRegistrationToken processToken{};
                target.webview->add_ProcessFailed(
                    Callback<ICoreWebView2ProcessFailedEventHandler>(
                        [index](ICoreWebView2*, ICoreWebView2ProcessFailedEventArgs*) -> HRESULT {
                            auto& p = g_projects[index];
                            p.browserProcessFailed = true;
                            p.inspectPending = false;
                            p.previousState = p.state;
                            p.state =
                                NormalizeObservedStateForGeneration(
                                    p,
                                    p.currentUrl,
                                    BrowserState::BrowserFailed
                                );
                            p.statusDetail =
                                p.state ==
                                    BrowserState::ConversationLimit
                                    ? L"Chat 대화 한도 도달 · 세션 인계 필요"
                                    : L"WebView process failure · 자동 재실행 안 함";
                            SetBrowserStatus(p);
                            return S_OK;
                        }).Get(),
                    &processToken
                );

                RECT client{};
                GetClientRect(target.panel, &client);
                LayoutMain();
                const std::wstring url =
                    RestoredProjectUrl(target);
                target.currentUrl = url;
                target.webview->Navigate(url.c_str());
                return S_OK;
            }).Get()
    );
    if (FAILED(createHr)) {
        pane.webviewCreating = false;
        pane.statusDetail = L"WebView2 controller 요청 실패";
        SetBrowserStatus(pane);
    }
}

void InitWebView() {
    wchar_t localAppData[MAX_PATH]{};
    size_t envLength = 0;
    _wgetenv_s(&envLength, localAppData, MAX_PATH, L"LOCALAPPDATA");
    std::filesystem::path dataDir =
        std::filesystem::path(envLength > 0 ? localAppData : L".") /
        L"WebCoder" / L"WebView2";
    std::error_code ec;
    std::filesystem::create_directories(dataDir, ec);

    auto options =
        Microsoft::WRL::Make<CoreWebView2EnvironmentOptions>();
    if (!options ||
        FAILED(options->put_AreBrowserExtensionsEnabled(TRUE))) {
        g_toolFolderSupported = false;
        g_toolFolderStatus = L"WebView2 확장 옵션 설정 실패";
        RefreshToolFolderControl();
    }

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        dataDir.c_str(),
        options ? options.Get() : nullptr,
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [](HRESULT result, ICoreWebView2Environment* environment) -> HRESULT {
                if (FAILED(result) || !environment) {
                    g_browserVersion = L"초기화 실패";
                    RefreshOverview();
                    return S_OK;
                }
                g_environment = environment;
                LPWSTR version = nullptr;
                if (SUCCEEDED(environment->get_BrowserVersionString(&version)) && version) {
                    g_browserVersion = std::wstring(version) + L" · 정상";
                    CoTaskMemFree(version);
                } else {
                    g_browserVersion = L"정상";
                }
                RefreshOverview();
                SetupWebView(0);
                if (g_visibleProjectCount >= 2) {
                    SetupWebView(1);
                }
                return S_OK;
            }).Get()
    );
    if (FAILED(hr)) {
        g_browserVersion = L"런타임 호출 실패";
    }
}


std::wstring ToolDoctorReport(const ProjectPane& pane) {
    const bool adUp = CanConnectLocal(18767);
    const bool dsUp = CanConnectLocal(7676);
    const std::wstring folder = ProjectFolderValue(pane);
    const bool dsRootAllowed =
        folder.empty() ? true : DevSpaceRootAllowed(folder);
    const std::wstring dsState = DevSpaceDoctorState(pane);
    const auto allowedRoots = DevSpaceAllowedRoots();

    std::wstring report =
        L"Tool Doctor (read-only)\n\n"
        L"AgentDock transport: " +
        std::wstring(adUp ? L"UP" : L"DOWN") + L"\n"
        L"DevSpace transport: " +
        std::wstring(dsUp ? L"UP" : L"DOWN") + L"\n"
        L"DevSpace state: " + dsState + L"\n"
        L"DevSpace allowedRoots count: " +
        std::to_wstring(allowedRoots.size()) + L"\n"
        L"Project root: " +
        (folder.empty() ? std::wstring(L"(미지정)") : folder) + L"\n"
        L"Project root allowed: " +
        std::wstring(dsRootAllowed ? L"YES" : L"NO") + L"\n"
        L"DOM tool signal: " +
        (pane.toolSignal.empty()
            ? std::wstring(L"(없음)")
            : pane.toolSignal) + L"\n"
        L"Desktop Commander: external recovery channel\n";

    if (pane.incidentActive) {
        report +=
            L"\nActive incident: " + pane.incidentId +
            L" / " + pane.incidentTool +
            L" / " + pane.incidentStatus + L"\n";
    }

    report +=
        L"\n주의: 이 basic doctor는 transport/config/root까지 확인합니다. "
        L"DevSpace open_workspace/read 같은 실제 MCP workspace 왕복 검증은 "
        L"Recovery Session에서 별도로 확인해야 합니다.";
    return report;
}

std::wstring OverviewToolDoctorReport() {
    return
        L"=== Project 1 ===\n" +
        ToolDoctorReport(g_projects[0]) +
        L"\n\n=== Project 2 ===\n" +
        ToolDoctorReport(g_projects[1]);
}

std::wstring SuggestedRecoveryTool(const ProjectPane& pane) {
    if (pane.toolSignal == L"AD_ERROR" ||
        !CanConnectLocal(18767)) {
        return L"AgentDock";
    }

    const std::wstring dsState = DevSpaceDoctorState(pane);
    if (pane.toolSignal == L"DS_ROOT_BLOCKED" ||
        pane.toolSignal == L"DS_TIMEOUT" ||
        dsState != L"UP") {
        return L"DevSpace";
    }

    return L"DevSpace";
}

bool BasicToolRecoveryPass(const ProjectPane& pane) {
    if (pane.incidentTool == L"AgentDock") {
        return CanConnectLocal(18767);
    }

    if (pane.incidentTool == L"DevSpace") {
        if (!CanConnectLocal(7676)) return false;
        const std::wstring folder = ProjectFolderValue(pane);
        if (!folder.empty() && !DevSpaceRootAllowed(folder)) {
            return false;
        }
        return true;
    }

    return false;
}

void MarkRecoveryVerified(ProjectPane& pane) {
    if (!pane.incidentActive ||
        !pane.recoveryReceiptConfirmed) {
        return;
    }

    pane.recoveryVerified = true;
    pane.incidentStatus = L"RECOVERED";
    WriteIncidentPackage(pane, L"RECOVERED");
    SaveProject(pane);

    if (pane.webview &&
        IsConcreteChatUrl(pane.linkedChatUrl)) {
        pane.currentUrl = pane.linkedChatUrl;
        pane.webview->Navigate(pane.linkedChatUrl.c_str());
    }
    SetBrowserStatus(pane);
}

void HandleProjectCommand(ProjectPane& pane, int offset) {
    switch (offset) {
    case PC_RENAME:
        if (!pane.renaming) {
            pane.renaming = true;
            SendMessageW(pane.nameEdit, EM_SETREADONLY, FALSE, 0);
            SetWindowTextW(pane.renameButton, L"저장");
            SetFocus(pane.nameEdit);
            SendMessageW(pane.nameEdit, EM_SETSEL, 0, -1);
        } else {
            std::wstring name = TrimText(GetText(pane.nameEdit));
            if (name.empty()) {
                MessageBoxW(g_main, L"프로젝트 이름은 비워 둘 수 없습니다.", L"이름 변경", MB_OK | MB_ICONWARNING);
                break;
            }
            pane.projectName = name;
            SetWindowTextW(pane.nameEdit, pane.projectName.c_str());
            SendMessageW(pane.nameEdit, EM_SETREADONLY, TRUE, 0);
            SetWindowTextW(pane.renameButton, L"이름 변경");
            pane.renaming = false;
            SaveProject(pane);
        }
        break;
    case PC_FOLDER_PICK: {
        std::wstring folder = BrowseForFolder(g_main);
        if (!folder.empty()) {
            SetWindowTextW(pane.folderEdit, folder.c_str());
            SaveProject(pane);
            SetBrowserStatus(pane);
        }
        break;
    }
    case PC_NAVIGATE:
        if (IsConcreteChatUrl(pane.linkedChatUrl)) {
            NavigateProject(pane, pane.linkedChatUrl);
        } else {
            MessageBoxW(
                g_main,
                L"이 프로젝트에 연결된 MAIN Chat이 아직 없습니다.",
                L"Chat 열기",
                MB_OK | MB_ICONINFORMATION
            );
        }
        break;
    case PC_SAFE_RESUME:
        SafeResume(pane);
        break;
    case PC_HANDOFF:
        if (!pane.handoffActive) {
            if (!IsConcreteChatUrl(pane.linkedChatUrl)) {
                MessageBoxW(
                    g_main,
                    L"먼저 이 프로젝트에 연결된 Chat이 필요합니다.",
                    L"세션 인계",
                    MB_OK | MB_ICONINFORMATION
                );
                break;
            }
            if (pane.state == BrowserState::Generating) {
                MessageBoxW(
                    g_main,
                    L"현재 GPT가 GENERATING 중입니다. 응답이 끝난 뒤 인계를 시작하세요.",
                    L"세션 인계",
                    MB_OK | MB_ICONINFORMATION
                );
                break;
            }
            std::wstring question =
                L"Generation " + std::to_wstring(pane.generation) +
                L"의 상태를 handoff package로 봉인하고 새 candidate Chat을 시작합니다.\n\n"
                L"기존 Chat 연결은 새 starter receipt가 확인될 때까지 유지됩니다. 계속할까요?";
            if (MessageBoxW(
                    g_main, question.c_str(), L"세션 인계",
                    MB_YESNO | MB_ICONQUESTION) != IDYES) {
                break;
            }
            if (PrepareHandoff(pane)) {
                SetBrowserStatus(pane);
                NavigateProject(pane, L"https://chatgpt.com/");
            }
        } else if (pane.handoffUncertain) {
            if (MessageBoxW(
                    g_main,
                    L"starter 전송 결과가 불명확합니다. 재전송하지 않습니다.\n\n"
                    L"candidate를 폐기하고 기존 Generation Chat으로 돌아갈까요?",
                    L"UNKNOWN_NO_REPLAY",
                    MB_YESNO | MB_ICONWARNING) == IDYES) {
                CancelHandoff(pane);
                SetBrowserStatus(pane);
            }
        } else if (!pane.handoffStarterSent) {
            if (pane.currentUrl == pane.handoffSourceUrl) {
                const int choice = MessageBoxW(
                    g_main,
                    L"아직 starter를 보내지 않았습니다.\n\n"
                    L"[예] 새 candidate Chat 준비를 계속합니다.\n"
                    L"[아니오] 인계를 취소하고 기존 Generation을 유지합니다.\n"
                    L"[취소] 현재 상태를 그대로 둡니다.",
                    L"세션 인계",
                    MB_YESNOCANCEL | MB_ICONQUESTION
                );
                if (choice == IDYES) {
                    NavigateProject(pane, L"https://chatgpt.com/");
                    pane.handoffStatus = L"새 Chat 준비";
                    SaveProject(pane);
                    SetBrowserStatus(pane);
                } else if (choice == IDNO) {
                    CancelHandoff(pane);
                    SetBrowserStatus(pane);
                }
            } else if (pane.state == BrowserState::Ready ||
                       pane.state == BrowserState::Complete) {
                if (MessageBoxW(
                        g_main,
                        L"새 candidate Chat에 안전 인계 starter를 정확히 1회 전송합니다.\n"
                        L"전송이 불명확하면 자동 재전송하지 않습니다. 계속할까요?",
                        L"Starter 전송",
                        MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    SendHandoffStarter(pane);
                }
            }
        }
        break;
    case PC_TOOL_RECOVERY:
        if (!pane.incidentActive) {
            if (!IsConcreteChatUrl(pane.linkedChatUrl)) {
                MessageBoxW(
                    g_main,
                    L"먼저 이 프로젝트에 연결된 MAIN Chat이 필요합니다.",
                    L"도구 복구",
                    MB_OK | MB_ICONINFORMATION
                );
                break;
            }
            if (pane.handoffActive) {
                MessageBoxW(
                    g_main,
                    L"세션 인계가 진행 중입니다. 인계를 완료하거나 취소한 뒤 도구 복구를 시작하세요.",
                    L"도구 복구",
                    MB_OK | MB_ICONINFORMATION
                );
                break;
            }
            if (pane.state == BrowserState::Generating) {
                MessageBoxW(
                    g_main,
                    L"현재 GPT가 GENERATING 중입니다. 응답이 끝난 뒤 Recovery Session을 시작하세요.",
                    L"도구 복구",
                    MB_OK | MB_ICONINFORMATION
                );
                break;
            }

            const std::wstring tool = SuggestedRecoveryTool(pane);
            const std::wstring doctor = ToolDoctorReport(pane);
            std::wstring question =
                doctor +
                L"\n\n임시 Recovery Session을 시작할까요?\n"
                L"기존 MAIN Chat과 Generation은 그대로 보존됩니다.\n"
                L"Recovery Session에서는 프로젝트 작업을 재실행하지 않고 " +
                tool + L" 진단/복구만 수행합니다.";

            if (MessageBoxW(
                    g_main,
                    question.c_str(),
                    L"Temporary Recovery Session",
                    MB_YESNO | MB_ICONQUESTION) != IDYES) {
                break;
            }

            if (PrepareRecoveryIncident(pane, tool)) {
                SetBrowserStatus(pane);
                NavigateProject(pane, L"https://chatgpt.com/");
            }
            break;
        }

        if (pane.recoveryUncertain ||
            pane.recoveryContinueUncertain) {
            if (MessageBoxW(
                    g_main,
                    L"Recovery 전송 결과가 불명확합니다. 재전송하지 않습니다.\n\n"
                    L"incident 기록을 UNKNOWN_NO_REPLAY로 남기고 원래 MAIN으로 돌아갈까요?",
                    L"UNKNOWN_NO_REPLAY",
                    MB_YESNO | MB_ICONWARNING) == IDYES) {
                CloseIncident(
                    pane,
                    L"CLOSED_UNKNOWN_NO_REPLAY",
                    true
                );
                SetBrowserStatus(pane);
            }
            break;
        }

        if (pane.recoveryChatUrl.empty()) {
            if (pane.currentUrl == pane.recoverySourceUrl) {
                NavigateProject(pane, L"https://chatgpt.com/");
                pane.incidentStatus = L"RECOVERY_CHAT_PREPARING";
                WriteIncidentPackage(
                    pane,
                    L"RECOVERY_CHAT_PREPARING"
                );
                SaveProject(pane);
                SetBrowserStatus(pane);
            } else if (
                pane.state == BrowserState::Ready ||
                pane.state == BrowserState::Complete
            ) {
                if (MessageBoxW(
                        g_main,
                        L"이 새 Chat에 Recovery starter를 정확히 1회 전송합니다.\n"
                        L"starter는 프로젝트 작업을 금지하고 도구 진단/복구만 지시합니다. 계속할까요?",
                        L"Recovery Starter",
                        MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    SendRecoveryStarter(pane);
                }
            }
            break;
        }

        if (!pane.recoveryStarterSent) {
            if (pane.currentUrl != pane.recoveryChatUrl) {
                NavigateProject(pane, pane.recoveryChatUrl);
            } else if (
                pane.state == BrowserState::Ready ||
                pane.state == BrowserState::Complete
            ) {
                if (MessageBoxW(
                        g_main,
                        L"Recovery starter를 정확히 1회 전송합니다. 전송 결과가 불명확하면 자동 재전송하지 않습니다. 계속할까요?",
                        L"Recovery Starter",
                        MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    SendRecoveryStarter(pane);
                }
            }
            break;
        }

        if (!pane.recoveryReceiptConfirmed) {
            MessageBoxW(
                g_main,
                L"Recovery starter의 user-message receipt를 확인 중입니다. 자동 재전송하지 않습니다.",
                L"Recovery Session",
                MB_OK | MB_ICONINFORMATION
            );
            break;
        }

        if (!pane.recoveryVerified) {
            if (pane.currentUrl != pane.recoveryChatUrl) {
                NavigateProject(pane, pane.recoveryChatUrl);
                break;
            }

            const std::wstring doctor = ToolDoctorReport(pane);
            if (!BasicToolRecoveryPass(pane)) {
                MessageBoxW(
                    g_main,
                    doctor.c_str(),
                    L"복구 확인 실패",
                    MB_OK | MB_ICONWARNING
                );
                break;
            }

            std::wstring verifyQuestion =
                doctor +
                L"\n\nBasic Tool Doctor는 통과했습니다.\n"
                L"Recovery Chat에서 실제 target project의 open_workspace/read 같은 "
                L"read-only 도구 검증까지 PASS한 것을 확인했습니까?\n\n"
                L"[예] RECOVERED로 표시하고 원래 MAIN으로 복귀합니다.\n"
                L"[아니오] Recovery Session을 계속 유지합니다.";

            if (MessageBoxW(
                    g_main,
                    verifyQuestion.c_str(),
                    L"복구 검증",
                    MB_YESNO | MB_ICONQUESTION) == IDYES) {
                MarkRecoveryVerified(pane);
            }
            break;
        }

        if (!pane.recoveryContinueSent) {
            if (pane.currentUrl != pane.linkedChatUrl) {
                NavigateProject(pane, pane.linkedChatUrl);
                SetBrowserStatus(pane);
            } else if (
                pane.state == BrowserState::Ready ||
                pane.state == BrowserState::Complete
            ) {
                if (MessageBoxW(
                        g_main,
                        L"원래 MAIN에 '복구 반영 후 계속' 안전 문구를 정확히 1회 보냅니다.\n"
                        L"기존 작업 자체는 재전송하지 않습니다. 계속할까요?",
                        L"복구 반영 후 계속",
                        MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    SendRecoveryContinue(pane);
                }
            }
            break;
        }

        MessageBoxW(
            g_main,
            L"복구 반영 문구의 receipt를 확인 중입니다.",
            L"Recovery Session",
            MB_OK | MB_ICONINFORMATION
        );
        break;
    case PC_NEXT_ACTION:
        SendNextAction(pane);
        break;
    case PC_CODEX_CHROME:
        OpenProjectChatForCodex(pane);
        break;
    case PC_RELOAD:
        if (pane.webview) pane.webview->Reload();
        break;
    case PC_NEW_CHAT:
        if (pane.handoffActive || pane.incidentActive) {
            MessageBoxW(
                g_main,
                pane.handoffActive
                    ? L"세션 인계 transaction이 진행 중입니다. 먼저 인계를 완료하거나 취소하세요."
                    : L"Temporary Recovery Session이 진행 중입니다. Recovery를 완료하거나 종료한 뒤 새 대화를 시작하세요.",
                L"새 대화",
                MB_OK | MB_ICONINFORMATION
            );
            break;
        }
        if (MessageBoxW(
                g_main,
                L"현재 프로젝트를 별도의 새 대화로 연결합니다.\n"
                L"이 작업은 안전 인계가 아니며, 첫 메시지 후 새 /c/... URL이 생기면 프로젝트 Chat 연결이 그 대화로 바뀝니다. 계속할까요?",
                L"새 대화",
                MB_YESNO | MB_ICONQUESTION) == IDYES) {
            pane.newChatArmed = true;
            pane.statusDetail = L"새 대화 연결 대기";
            NavigateProject(pane, L"https://chatgpt.com/");
            SetBrowserStatus(pane);
        }
        break;
    case PC_OPEN_FOLDER: {
        std::wstring folder = ProjectFolderValue(pane);
        if (!folder.empty() && std::filesystem::exists(folder)) {
            ShellExecuteW(g_main, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else {
            MessageBoxW(g_main, L"유효한 프로젝트 폴더를 먼저 선택해 주세요.", L"폴더 열기", MB_OK | MB_ICONINFORMATION);
        }
        break;
    }
    case PC_BRIDGE_TEST:
        RunBridgeProbe(pane);
        SetBrowserStatus(pane);
        break;
    case PC_MORE: {
        pane.utilitiesVisible = !pane.utilitiesVisible;
        HWND moreButton = GetDlgItem(
            pane.panel,
            ProjectBase(pane.index) + PC_MORE
        );
        if (moreButton) {
            SetWindowTextW(
                moreButton,
                pane.utilitiesVisible ? L"▲" : L"▼"
            );
        }
        LayoutMain();
        break;
    }
    default:
        break;
    }
}



enum class ButtonRole {
    Primary,
    AccentOutline,
    Warning,
    Secondary,
    Utility
};

int ProjectOffsetFromId(UINT id) {
    for (int i = 0; i < 2; ++i) {
        const int base = ProjectBase(i);
        if (static_cast<int>(id) > base &&
            static_cast<int>(id) < base + 100) {
            return static_cast<int>(id) - base;
        }
    }
    return 0;
}

ButtonRole ButtonRoleForId(UINT id) {
    if (id == ID_OVERVIEW_REFRESH) return ButtonRole::Primary;
    if (id == ID_OVERVIEW_REPAIRS) return ButtonRole::Utility;
    if (id == ID_PROJECT_COUNT_ONE ||
        id == ID_PROJECT_COUNT_TWO ||
        id == ID_AUTO_RECOVERY_TOGGLE ||
        id == ID_TOOL_FOLDER_TOGGLE) {
        return ButtonRole::AccentOutline;
    }
    if (id == ID_CODEX_HELP) return ButtonRole::Utility;

    const int offset = ProjectOffsetFromId(id);
    switch (offset) {
    case PC_NEXT_ACTION:
        return ButtonRole::Primary;
    case PC_NAVIGATE:
        return ButtonRole::AccentOutline;
    case PC_SAFE_RESUME:
    case PC_TOOL_RECOVERY:
        return ButtonRole::Warning;
    case PC_HANDOFF:
    case PC_NEW_CHAT:
        return ButtonRole::Secondary;
    case PC_RENAME:
    case PC_FOLDER_PICK:
    case PC_MORE:
        return ButtonRole::Utility;
    default:
        return ButtonRole::Utility;
    }
}

void FillRoundedButton(
    HDC dc,
    RECT rc,
    COLORREF fillColor,
    COLORREF borderColor,
    int radius
) {
    HBRUSH brush = CreateSolidBrush(fillColor);
    HPEN pen = CreatePen(PS_SOLID, 1, borderColor);
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    RoundRect(
        dc,
        rc.left,
        rc.top,
        rc.right,
        rc.bottom,
        radius,
        radius
    );
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);
}

void DrawModernButton(const DRAWITEMSTRUCT* item) {
    if (!item) return;

    const bool disabled = (item->itemState & ODS_DISABLED) != 0;
    const bool pressed = (item->itemState & ODS_SELECTED) != 0;
    const bool focused = (item->itemState & ODS_FOCUS) != 0;
    const ButtonRole role = ButtonRoleForId(item->CtlID);

    COLORREF fill = g_button;
    COLORREF border = g_border;
    COLORREF text = g_text;
    HFONT font = g_font;

    if (disabled) {
        fill = RGB(22, 26, 32);
        border = RGB(37, 43, 51);
        text = RGB(88, 97, 107);
    } else {
        switch (role) {
        case ButtonRole::Primary:
            fill = pressed ? g_accentPressed : g_accent;
            border = fill;
            text = RGB(255, 255, 255);
            font = g_fontBold;
            break;
        case ButtonRole::AccentOutline:
            fill = pressed ? RGB(30, 45, 62) : g_button;
            border = g_accent;
            text = RGB(144, 190, 255);
            font = g_fontBold;
            break;
        case ButtonRole::Warning:
            fill = pressed ? g_warningPressed : g_warning;
            border = fill;
            text = RGB(255, 255, 255);
            font = g_fontBold;
            break;
        case ButtonRole::Secondary:
            fill = pressed ? g_buttonPressed : g_button;
            border = g_border;
            text = g_text;
            break;
        case ButtonRole::Utility:
            fill = pressed ? RGB(28, 33, 40) : g_panel;
            border = RGB(38, 44, 52);
            text = g_muted;
            break;
        }
    }

    RECT rc = item->rcItem;
    rc.left += 1;
    rc.top += 1;
    rc.right -= 1;
    rc.bottom -= 1;
    FillRoundedButton(item->hDC, rc, fill, border, 8);

    wchar_t label[256]{};
    GetWindowTextW(item->hwndItem, label, 256);

    SetBkMode(item->hDC, TRANSPARENT);
    SetTextColor(item->hDC, text);

    const int projectOffset =
        item->CtlID >= 1000
            ? (static_cast<int>(item->CtlID) - 1000) % 100
            : -1;
    if (projectOffset == PC_MORE) {
        const bool expanded = lstrcmpW(label, L"▲") == 0;
        const int cx = (rc.left + rc.right) / 2;
        const int cy = (rc.top + rc.bottom) / 2;
        POINT points[3]{};
        if (expanded) {
            points[0] = POINT{cx - 5, cy + 3};
            points[1] = POINT{cx + 5, cy + 3};
            points[2] = POINT{cx, cy - 3};
        } else {
            points[0] = POINT{cx - 5, cy - 3};
            points[1] = POINT{cx + 5, cy - 3};
            points[2] = POINT{cx, cy + 3};
        }
        HBRUSH triangleBrush = CreateSolidBrush(text);
        HGDIOBJ oldBrush = SelectObject(item->hDC, triangleBrush);
        HGDIOBJ oldPen = SelectObject(item->hDC, GetStockObject(NULL_PEN));
        Polygon(item->hDC, points, 3);
        SelectObject(item->hDC, oldPen);
        SelectObject(item->hDC, oldBrush);
        DeleteObject(triangleBrush);
    } else {
        HGDIOBJ oldFont = SelectObject(item->hDC, font);
        RECT textRc = rc;
        textRc.left += 8;
        textRc.right -= 8;
        DrawTextW(
            item->hDC,
            label,
            -1,
            &textRc,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS
        );
        SelectObject(item->hDC, oldFont);
    }

    if (focused && !disabled) {
        RECT focusRc = rc;
        InflateRect(&focusRc, -3, -3);
        HPEN focusPen = CreatePen(
            PS_DOT, 1,
            role == ButtonRole::Primary ? RGB(220, 235, 255) : g_accent
        );
        HGDIOBJ oldPen = SelectObject(item->hDC, focusPen);
        HGDIOBJ oldBrush = SelectObject(
            item->hDC,
            GetStockObject(NULL_BRUSH)
        );
        RoundRect(
            item->hDC,
            focusRc.left,
            focusRc.top,
            focusRc.right,
            focusRc.bottom,
            6,
            6
        );
        SelectObject(item->hDC, oldBrush);
        SelectObject(item->hDC, oldPen);
        DeleteObject(focusPen);
    }
}

void DrawMainTab(const DRAWITEMSTRUCT* item) {
    if (!item) return;
    const bool isOverview = item->CtlID == ID_TAB_OVERVIEW;
    const bool active =
        (isOverview && g_showOverview) ||
        (!isOverview && !g_showOverview);

    RECT rc = item->rcItem;
    HBRUSH fill = CreateSolidBrush(active ? g_panel : g_bg);
    FillRect(item->hDC, &rc, fill);
    DeleteObject(fill);

    HPEN border = CreatePen(
        PS_SOLID, 1,
        active ? g_border : RGB(38, 44, 52)
    );
    HGDIOBJ oldPen = SelectObject(item->hDC, border);
    MoveToEx(item->hDC, rc.left, rc.bottom - 1, nullptr);
    LineTo(item->hDC, rc.left, rc.top);
    LineTo(item->hDC, rc.right - 1, rc.top);
    LineTo(item->hDC, rc.right - 1, rc.bottom);
    if (!active) {
        LineTo(item->hDC, rc.left, rc.bottom - 1);
    }
    SelectObject(item->hDC, oldPen);
    DeleteObject(border);

    if (active) {
        HPEN accent = CreatePen(PS_SOLID, 2, g_accent);
        oldPen = SelectObject(item->hDC, accent);
        MoveToEx(item->hDC, rc.left + 1, rc.top + 1, nullptr);
        LineTo(item->hDC, rc.right - 2, rc.top + 1);
        SelectObject(item->hDC, oldPen);
        DeleteObject(accent);
    }

    const wchar_t* label = isOverview ? L"개요" : L"작업";
    SetBkMode(item->hDC, TRANSPARENT);
    SetTextColor(item->hDC, active ? g_text : g_muted);
    HFONT font = active ? g_fontBold : g_font;
    HGDIOBJ oldFont = SelectObject(item->hDC, font);
    DrawTextW(
        item->hDC, label, -1, &rc,
        DT_CENTER | DT_VCENTER | DT_SINGLELINE
    );
    SelectObject(item->hDC, oldFont);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        return 0;
    case WM_SIZE:
        LayoutMain();
        return 0;
    case WM_TIMER:
        if (wParam == kMonitorTimer) {
            for (auto& pane : g_projects) {
                if (pane.monitoring) InspectProject(pane);
            }
            ++g_healthHeartbeatTicks;
            if (g_healthHeartbeatTicks >= 6) {
                g_healthHeartbeatTicks = 0;
                RefreshOverview();
            }
            return 0;
        }
        return 0;
    case WM_NOTIFY: {
        auto* hdr = reinterpret_cast<NMHDR*>(lParam);
        if (hdr && hdr->code == TTN_GETDISPINFOW) {
            auto* info =
                reinterpret_cast<NMTTDISPINFOW*>(lParam);
            for (auto& pane : g_projects) {
                if (hdr->idFrom ==
                    reinterpret_cast<UINT_PTR>(
                        pane.taskEdit
                    )) {
                    RefreshTaskTooltipText(pane);
                    info->lpszText =
                        const_cast<wchar_t*>(
                            pane.taskTooltipText.c_str()
                        );
                    return 0;
                }
            }
        }
        break;
    }
    case WM_DRAWITEM: {
        const auto* item = reinterpret_cast<const DRAWITEMSTRUCT*>(lParam);
        if (!item) break;
        if (item->CtlID == ID_TAB_OVERVIEW ||
            item->CtlID == ID_TAB_WORK) {
            DrawMainTab(item);
            return TRUE;
        }
        if (item->CtlType == ODT_BUTTON) {
            DrawModernButton(item);
            return TRUE;
        }
        break;
    }
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);

        if (id == ID_TAB_OVERVIEW) { ShowView(true); return 0; }
        if (id == ID_TAB_WORK) { ShowView(false); return 0; }
        if (id == ID_OVERVIEW_REFRESH) { RefreshOverview(); return 0; }
        if (id == ID_PROJECT_COUNT_ONE) {
            SetVisibleProjectCount(1, true);
            return 0;
        }
        if (id == ID_PROJECT_COUNT_TWO) {
            SetVisibleProjectCount(2, true);
            return 0;
        }
        if (id == ID_TOOL_FOLDER_TOGGLE) {
            if (!g_toolFolderSupported || g_toolFolderBusy) return 0;
            for (const auto& pane : g_projects) {
                const ProjectWorkSnapshot work =
                    ReadProjectWorkSnapshot(pane);
                if ((work.task.found && work.task.active) ||
                    work.inProgress ||
                    ProjectHasLiveTransaction(pane) ||
                    pane.nextActionUncertain ||
                    pane.nextActionSendIntentRecorded ||
                    pane.state == BrowserState::Generating ||
                    pane.state == BrowserState::StalledSuspected) {
                    MessageBoxW(
                        hwnd,
                        L"진행 중인 작업/전송 transaction이 있습니다.\n"
                        L"완료 확인 후 도구 접기 설정을 변경하세요.",
                        L"도구 접기",
                        MB_OK | MB_ICONINFORMATION
                    );
                    return 0;
                }
            }
            g_toolFolderDesired = !g_toolFolderDesired;
            IniWrite(
                L"General",
                L"ToolFolderEnabled",
                g_toolFolderDesired ? L"1" : L"0"
            );
            ApplyToolFolderSetting();
            return 0;
        }
        if (id == ID_AUTO_RECOVERY_TOGGLE) {
            g_autoSafeRecovery = !g_autoSafeRecovery;
            IniWrite(
                L"General",
                L"AutoSafeRecovery",
                g_autoSafeRecovery ? L"1" : L"0"
            );
            for (auto& pane : g_projects) {
                if (!g_autoSafeRecovery) {
                    ResetAutoRecoveryEvidence(pane);
                }
                RefreshUserFacingTaskMemo(pane);
                SetBrowserStatus(pane);
            }
            RefreshAutoRecoveryControl();
            return 0;
        }
        if (id == ID_OVERVIEW_REPAIRS) {
            std::filesystem::path repairs = std::filesystem::path(g_appDir) / L"repairs";
            ShellExecuteW(hwnd, L"open", repairs.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        if (id == ID_REPAIR_BROWSER) {
            std::wstring info = L"Microsoft Edge WebView2 Runtime\n" + g_browserVersion +
                L"\n\n표시 프로젝트는 1개/2개를 선택할 수 있습니다. 활성 프로젝트 WebView는 같은 WEB CODER 전용 프로필을 공유하여 로그인 상태를 함께 사용합니다.";
            MessageBoxW(hwnd, info.c_str(), L"Embedded Browser", MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        if (id == ID_BRIDGE_INFO) {
            std::wstring info =
                L"Project Bridge\n\n"
                L"- 각 프로젝트에 stable project_id를 부여합니다.\n"
                L"- 선택한 project root 아래에서만 command session을 허용합니다.\n"
                L"- 현재 UI에서는 read-only 'cd' probe만 명시적 버튼으로 실행합니다.\n"
                L"- receipt는 WEB CODER\\bridge\\<project_id>\\receipts에 저장됩니다.\n"
                L"- AD/DS/DC 역할은 고정하지 않습니다. 작업에 가장 적합한 정상 도구를 우선 사용하고, 실패/ROOT_BLOCKED/timeout이면 상태를 확인한 뒤 다른 정상 도구로 전환합니다.\n"
                L"- 이 PC(gram)의 DevSpace는 `DevSpace`이며 `DevSpace 2`는 다른 컴퓨터용입니다.";
            MessageBoxW(hwnd, info.c_str(), L"Project Bridge", MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        if (id == ID_REPAIR_AD) {
            std::wstring info =
                L"AgentDock Tool Doctor\n\ntransport: " +
                std::wstring(
                    CanConnectLocal(18767)
                        ? L"UP"
                        : L"DOWN"
                ) +
                L"\n\nAgentDock은 task/checkpoint 확인에 유리하지만 역할을 고정하지 않습니다. "
                L"실패하거나 더 적합한 도구가 있으면 DevSpace/Desktop Commander 등 정상 도구로 전환합니다. "
                L"자동 재시작·원래 작업 재전송은 하지 않습니다.";
            MessageBoxW(
                hwnd,
                info.c_str(),
                L"AgentDock Tool Doctor",
                MB_OK | MB_ICONINFORMATION
            );
            return 0;
        }
        if (id == ID_REPAIR_DS) {
            const std::wstring report =
                OverviewToolDoctorReport();
            MessageBoxW(
                hwnd,
                report.c_str(),
                L"DevSpace Tool Doctor",
                MB_OK | MB_ICONINFORMATION
            );
            return 0;
        }
        if (id == ID_REPAIR_DC) {
            MessageBoxW(
                hwnd,
                L"Desktop Commander는 Windows process/file/UI 확인에 강한 외부 통로입니다.\n\n"
                L"역할을 고정하지 않으며 AD/DS가 실패하거나 ROOT_BLOCKED/timeout인 경우 같은 목표를 안전하게 달성할 수 있으면 DC로 전환할 수 있습니다. "
                L"반대로 DC보다 AD/DS가 더 적합하면 그쪽을 사용합니다.",
                L"Desktop Commander",
                MB_OK | MB_ICONINFORMATION
            );
            return 0;
        }
        if (id == ID_REPAIR_DISK) {
            ShellExecuteW(hwnd, L"open", L"C:\\", nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        if (id == ID_CODEX_HELP) {
            MessageBoxW(
                hwnd,
                L"Codex로 현재 Chat 넘기기\n\n"
                L"권장 경로:\n"
                L"1. 작업 화면에서 해당 프로젝트의 ▼를 펼칩니다.\n"
                L"2. `Codex Chrome`을 누르면 현재 concrete Chat을 일반 Chrome 새 창으로 엽니다. 현재 화면이 concrete Chat이 아니면 연결된 MAIN Chat으로 fallback합니다.\n"
                L"3. 열린 Chrome 창을 그대로 포커스한 상태에서 Codex 입력창의 + > `Chrome 첨부`를 사용합니다.\n\n"
                L"이 경로는 WebCoder 자체 Appshot에 의존하지 않고 동일 Chat URL을 일반 Chrome으로 내보냅니다. Chat 전송, handoff, recovery, next-action 상태는 변경하지 않습니다.\n\n"
                L"이 PC에서는 `WebCoder 첨부` 항목도 보이지만 실제 첨부 성공이 안정적이지 않아 권장하지 않습니다. Chrome Appshot 역시 환경에 따라 재시도가 필요할 수 있습니다. 실제 소스/프로젝트 전체가 필요한 코딩 작업은 project folder/repo도 Codex에서 별도로 확인하세요.",
                L"Codex로 넘기기",
                MB_OK | MB_ICONINFORMATION
            );
            return 0;
        }

        for (auto& pane : g_projects) {
            int base = ProjectBase(pane.index);
            if (id > base && id < base + 100) {
                int offset = id - base;
                if (code == EN_KILLFOCUS &&
                    (offset == PC_FOLDER || offset == PC_TASK)) {
                    if (offset == PC_TASK) {
                        RefreshTaskTooltipText(pane);
                    }
                    SaveProject(pane);
                    SetBrowserStatus(pane);
                } else if (code == BN_CLICKED) {
                    HandleProjectCommand(pane, offset);
                }
                return 0;
            }
        }
        break;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, g_text);
        SetBkColor(dc, g_panel);
        return reinterpret_cast<LRESULT>(g_panelBrush);
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        SetTextColor(dc, g_text);
        SetBkColor(dc, g_edit);
        return reinterpret_cast<LRESULT>(g_editBrush);
    }
    case WM_ERASEBKGND: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(reinterpret_cast<HDC>(wParam), &rc, g_bgBrush);
        return 1;
    }
    case WM_CLOSE:
        for (auto& pane : g_projects) SaveProject(pane);
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, kMonitorTimer);
        for (auto& pane : g_projects) {
            if (pane.controller) pane.controller->Close();
            pane.webview.Reset();
            pane.controller.Reset();
        }
        g_environment.Reset();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void CreateUi(HWND hwnd) {
    g_tabOverview = MakeControl(L"BUTTON", L"개요", BS_OWNERDRAW, hwnd, ID_TAB_OVERVIEW);
    g_tabWork = MakeControl(L"BUTTON", L"작업", BS_OWNERDRAW, hwnd, ID_TAB_WORK);

    g_overview = MakeControl(L"STATIC", L"", WS_CLIPCHILDREN, hwnd, 0);
    g_work = MakeControl(L"STATIC", L"", WS_CLIPCHILDREN, hwnd, 0);
    EnableContainerForwarding(g_overview);
    EnableContainerForwarding(g_work);

    CreateOverview();
    CreateProjectPane(0);
    CreateProjectPane(1);

    ShowView(true);
    LayoutMain();
    RefreshOverview();
}

} // namespace

int APIENTRY wWinMain(HINSTANCE hInstance, HINSTANCE, LPWSTR, int nCmdShow) {
    g_instance = hInstance;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    wchar_t modulePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, modulePath, MAX_PATH);
    std::filesystem::path moduleDir = std::filesystem::path(modulePath).parent_path();
    if (moduleDir.filename() == L"build") moduleDir = moduleDir.parent_path();
    g_appDir = moduleDir.wstring();
    g_iniPath = (moduleDir / L"webcoder.ini").wstring();
    g_visibleProjectCount = ReadVisibleProjectCount();
    g_autoSafeRecovery =
        IniRead(L"General", L"AutoSafeRecovery", L"1") != L"0";
    g_toolFolderDesired =
        IniRead(L"General", L"ToolFolderEnabled", L"0") == L"1";
    g_toolFolderExtensionId =
        IniRead(L"General", L"ToolFolderExtensionId", L"");

    HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(com)) return 2;

    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);

    INITCOMMONCONTROLSEX icc{
        sizeof(icc),
        ICC_STANDARD_CLASSES | ICC_PROGRESS_CLASS | ICC_WIN95_CLASSES
    };
    InitCommonControlsEx(&icc);

    g_bgBrush = CreateSolidBrush(g_bg);
    g_panelBrush = CreateSolidBrush(g_panel);
    g_editBrush = CreateSolidBrush(g_edit);
    g_font = CreateFontW(
        -18, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI"
    );
    g_fontBold = CreateFontW(
        -20, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI"
    );

    HICON appIcon = reinterpret_cast<HICON>(
        LoadImageW(
            hInstance,
            MAKEINTRESOURCEW(kAppIconResource),
            IMAGE_ICON,
            GetSystemMetrics(SM_CXICON),
            GetSystemMetrics(SM_CYICON),
            LR_DEFAULTCOLOR
        )
    );
    HICON appIconSmall = reinterpret_cast<HICON>(
        LoadImageW(
            hInstance,
            MAKEINTRESOURCEW(kAppIconResource),
            IMAGE_ICON,
            GetSystemMetrics(SM_CXSMICON),
            GetSystemMetrics(SM_CYSMICON),
            LR_DEFAULTCOLOR
        )
    );
    if (!appIcon) {
        appIcon = LoadIcon(nullptr, IDI_APPLICATION);
    }
    if (!appIconSmall) {
        appIconSmall = appIcon;
    }

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = appIcon;
    wc.hIconSm = appIconSmall;
    wc.hbrBackground = g_bgBrush;
    wc.lpszClassName = L"WebCoderMainWindow";
    if (!RegisterClassExW(&wc)) return 3;

    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int workW = work.right - work.left;
    int workH = work.bottom - work.top;
    int width = std::min(kDefaultWidth, workW);
    int height = std::min(kDefaultHeight, workH);
    int x = work.left + std::max(0, (workW - width) / 2);
    int y = work.top + std::max(0, (workH - height) / 2);

    g_main = CreateWindowExW(
        0, wc.lpszClassName, kAppTitle,
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        x, y, width, height,
        nullptr, nullptr, hInstance, nullptr
    );
    if (!g_main) return 4;

    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_main, 20, &dark, sizeof(dark));

    CreateUi(g_main);
    ShowWindow(g_main, nCmdShow);
    UpdateWindow(g_main);

    InitWebView();
    SetTimer(g_main, kMonitorTimer, kMonitorIntervalMs, nullptr);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_font) DeleteObject(g_font);
    if (g_fontBold) DeleteObject(g_fontBold);
    if (g_bgBrush) DeleteObject(g_bgBrush);
    if (g_panelBrush) DeleteObject(g_panelBrush);
    if (g_editBrush) DeleteObject(g_editBrush);
    WSACleanup();
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
