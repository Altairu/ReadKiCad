// ReadKiCad.cpp : NCVC 用 KiCad 読み込みアドイン DLL

#include <windows.h>
#include <commdlg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

#pragma warning(push)
#pragma warning(disable: 4828)
#include "NCVCaddin.h"
#pragma warning(pop)
#include "readkicad_core.h"
#include "resource.h"

#ifndef SIZEOF
#define SIZEOF(array) (sizeof(array) / sizeof((array)[0]))
#endif

static const char* g_szFileExt[] = {
    "gbr", "drl", "xln", "exc", "gbl", "gtl", "gm1", "gko"
};
static const char* g_szModuleName = "ReadKiCad";
static const char* g_szSerialFunc = "ReadKiCad";
static const char* g_szBatchFunc = "ReadKiCad_Batch";

struct PendingInput {
    std::wstring path;
    int32_t kind;
};

static HMODULE g_hModule = NULL;
static RkOptions g_options;
static RkCuttingParams g_cuttingParams;
static void SavePresetWithDialog(HWND hDlg);
static void LoadPresetWithDialog(HWND hDlg);
static int32_t g_autoExportNci = 0;
static int32_t g_prefixNciByBoard = 0;
static std::vector<PendingInput> g_pendingBatchInputs;
static std::wstring g_lastDir;

static BOOL ConvertWideToUtf8(const wchar_t* src, std::string& outUtf8)
{
    if (!src) {
        return FALSE;
    }
    int utf8Len = ::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, src, -1, NULL, 0, NULL, NULL);
    if (utf8Len <= 0) {
        return FALSE;
    }
    std::vector<char> utf8Buf(static_cast<size_t>(utf8Len));
    if (::WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, src, -1, utf8Buf.data(), utf8Len, NULL, NULL) <= 0) {
        return FALSE;
    }
    outUtf8.assign(utf8Buf.data());
    return TRUE;
}

static BOOL ConvertUtf8ToWide(const char* src, std::wstring& outWide)
{
    if (!src) {
        return FALSE;
    }
    int wideLen = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, -1, NULL, 0);
    if (wideLen <= 0) {
        return FALSE;
    }
    std::vector<wchar_t> wideBuf(static_cast<size_t>(wideLen));
    if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, src, -1, wideBuf.data(), wideLen) <= 0) {
        return FALSE;
    }
    outWide.assign(wideBuf.data());
    return TRUE;
}

static BOOL ConvertAcpToWide(const char* src, std::wstring& outWide)
{
    if (!src) {
        return FALSE;
    }
    int wideLen = ::MultiByteToWideChar(CP_ACP, 0, src, -1, NULL, 0);
    if (wideLen <= 0) {
        return FALSE;
    }
    std::vector<wchar_t> wideBuf(static_cast<size_t>(wideLen));
    if (::MultiByteToWideChar(CP_ACP, 0, src, -1, wideBuf.data(), wideLen) <= 0) {
        return FALSE;
    }
    outWide.assign(wideBuf.data());
    return TRUE;
}

static BOOL ConvertWideToAcp(const wchar_t* src, std::string& outAcp)
{
    if (!src) {
        return FALSE;
    }
    UINT codePage = ::GetACP();
    DWORD flags = (codePage == CP_UTF8) ? WC_ERR_INVALID_CHARS : WC_NO_BEST_FIT_CHARS;
    BOOL usedDefaultChar = FALSE;
    BOOL* usedDefaultCharPtr = (codePage == CP_UTF8) ? NULL : &usedDefaultChar;
    int acpLen = ::WideCharToMultiByte(codePage, flags, src, -1, NULL, 0, NULL, NULL);
    if (acpLen <= 0) {
        return FALSE;
    }
    std::vector<char> acpBuf(static_cast<size_t>(acpLen));
    if (::WideCharToMultiByte(codePage, flags, src, -1, acpBuf.data(), acpLen, NULL, usedDefaultCharPtr) <= 0 ||
        usedDefaultChar) {
        return FALSE;
    }
    outAcp.assign(acpBuf.data());
    return TRUE;
}

static void FormatDouble(double val, char* buf, size_t bufSize)
{
    if (!std::isfinite(val)) {
        _snprintf_s(buf, bufSize, _TRUNCATE, "0");
        return;
    }
    if (std::fabs(val) < 1e-9) {
        val = 0.0;
    }
    _snprintf_s(buf, bufSize, _TRUNCATE, "%.6f", val);
    char* dot = strchr(buf, '.');
    if (dot) {
        char* end = buf + strlen(buf);
        while (end > dot && *(end - 1) == '0') {
            --end;
        }
        if (end > dot && *(end - 1) == '.') {
            --end;
        }
        *end = '\0';
    }
    if (strcmp(buf, "-0") == 0) {
        _snprintf_s(buf, bufSize, _TRUNCATE, "0");
    }
}

static std::wstring ExtractDirectoryPath(const std::wstring& fullPath)
{
    size_t pos = fullPath.find_last_of(L"\\/");
    if (pos == std::wstring::npos) {
        return std::wstring();
    }
    if (pos == 2 && fullPath.size() >= 3 && fullPath[1] == L':') {
        return fullPath.substr(0, 3);
    }
    if (pos == 0) {
        return fullPath.substr(0, 1);
    }
    return fullPath.substr(0, pos);
}

static std::wstring ToLowerAscii(const std::wstring& s)
{
    std::wstring out = s;
    for (size_t i = 0; i < out.size(); ++i) {
        if (out[i] >= L'A' && out[i] <= L'Z') {
            out[i] = static_cast<wchar_t>(out[i] - L'A' + L'a');
        }
    }
    return out;
}

static std::wstring ExtractBoardPrefix(const std::wstring& fullPath)
{
    size_t slash = fullPath.find_last_of(L"\\/");
    std::wstring fileName = (slash == std::wstring::npos) ? fullPath : fullPath.substr(slash + 1);
    size_t dot = fileName.find_last_of(L'.');
    std::wstring stem = (dot == std::wstring::npos) ? fileName : fileName.substr(0, dot);

    static const wchar_t* kSuffixes[] = {
        L"-edge_cuts", L"_edge_cuts", L"-edge.cuts", L"_edge.cuts",
        L"-b_cu", L"_b_cu", L"-b.cu", L"_b.cu",
        L"-f_cu", L"_f_cu", L"-f.cu", L"_f.cu",
        L"-cubottom", L"_cubottom", L"-cutop", L"_cutop",
        L"-npth", L"_npth", L"-pth", L"_pth",
        L"-drl", L"_drl", L"-outline", L"_outline", L"-boardoutline", L"_boardoutline", L"-profile", L"_profile"
    };
    std::wstring lowerStem = ToLowerAscii(stem);
    for (size_t i = 0; i < SIZEOF(kSuffixes); ++i) {
        std::wstring suf(kSuffixes[i]);
        if (lowerStem.size() > suf.size() &&
            lowerStem.compare(lowerStem.size() - suf.size(), suf.size(), suf) == 0) {
            stem.erase(stem.size() - suf.size());
            break;
        }
    }
    return stem;
}
static BOOL ConvertAcpToUtf8(const char* src, std::string& outUtf8)
{
    if (!src) {
        return FALSE;
    }
    int wideLen = ::MultiByteToWideChar(CP_ACP, 0, src, -1, NULL, 0);
    if (wideLen <= 0) {
        return FALSE;
    }
    std::vector<wchar_t> wideBuf(static_cast<size_t>(wideLen));
    if (::MultiByteToWideChar(CP_ACP, 0, src, -1, wideBuf.data(), wideLen) <= 0) {
        return FALSE;
    }
    int utf8Len = ::WideCharToMultiByte(CP_UTF8, 0, wideBuf.data(), -1, NULL, 0, NULL, NULL);
    if (utf8Len <= 0) {
        return FALSE;
    }
    std::vector<char> utf8Buf(static_cast<size_t>(utf8Len));
    if (::WideCharToMultiByte(CP_UTF8, 0, wideBuf.data(), -1, utf8Buf.data(), utf8Len, NULL, NULL) <= 0) {
        return FALSE;
    }
    outUtf8.assign(utf8Buf.data());
    return TRUE;
}

static DWORD RegReadDword(HKEY hKey, const char* name, DWORD defVal)
{
    DWORD val = 0;
    DWORD type = 0;
    DWORD size = sizeof(val);
    if (::RegQueryValueExA(hKey, name, NULL, &type, reinterpret_cast<LPBYTE>(&val), &size) == ERROR_SUCCESS &&
        type == REG_DWORD) {
        return val;
    }
    return defVal;
}

static double RegReadDouble(HKEY hKey, const char* name, double defVal)
{
    char buf[64] = { 0 };
    DWORD type = 0;
    DWORD size = sizeof(buf);
    if (::RegQueryValueExA(hKey, name, NULL, &type, reinterpret_cast<LPBYTE>(buf), &size) == ERROR_SUCCESS &&
        type == REG_SZ && buf[0] != '\0') {
        char* endPtr = NULL;
        double v = strtod(buf, &endPtr);
        if (endPtr != buf) {
            return v;
        }
    }
    return defVal;
}

static void RegWriteDword(HKEY hKey, const char* name, DWORD val)
{
    ::RegSetValueExA(hKey, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&val), sizeof(val));
}

static void RegWriteDouble(HKEY hKey, const char* name, double val)
{
    char buf[64] = { 0 };
    FormatDouble(val, buf, sizeof(buf));
    ::RegSetValueExA(hKey, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(buf), static_cast<DWORD>(strlen(buf) + 1));
}

static void LoadOptionsFromRegistry(void)
{
    g_options = rk_default_options();
    g_cuttingParams = rk_default_cutting_params();
    g_autoExportNci = 0;
    g_prefixNciByBoard = 0;
    HKEY hKey = NULL;
    if (NCVC_CreateRegKey(g_szModuleName, &hKey) != ERROR_SUCCESS || !hKey) {
        return;
    }

    g_options.mirror_axis = static_cast<int32_t>(RegReadDword(hKey, "MirrorAxis", static_cast<DWORD>(g_options.mirror_axis)));
    g_options.isolation_enabled = static_cast<int32_t>(RegReadDword(hKey, "IsolationEnabled", static_cast<DWORD>(g_options.isolation_enabled)));
    g_options.tool_diameter = RegReadDouble(hKey, "ToolDiameter", g_options.tool_diameter);
    g_options.isolation_passes = static_cast<int32_t>(RegReadDword(hKey, "IsolationPasses", static_cast<DWORD>(g_options.isolation_passes)));
    g_options.isolation_overlap = RegReadDouble(hKey, "IsolationOverlap", g_options.isolation_overlap);
    g_options.simplify_tolerance = RegReadDouble(hKey, "SimplifyTolerance", g_options.simplify_tolerance);
    g_options.drill_as_points = static_cast<int32_t>(RegReadDword(hKey, "DrillAsPoints", static_cast<DWORD>(g_options.drill_as_points)));
    g_options.auto_origin = static_cast<int32_t>(RegReadDword(hKey, "AutoOrigin", static_cast<DWORD>(g_options.auto_origin)));
    g_options.edge_cut_mode = static_cast<int32_t>(RegReadDword(hKey, "EdgeCutMode", static_cast<DWORD>(g_options.edge_cut_mode)));
    g_options.edge_tool_diameter = RegReadDouble(hKey, "EdgeToolDiameter", g_options.edge_tool_diameter);
    g_options.edge_margin = RegReadDouble(hKey, "EdgeMargin", g_options.edge_margin);
    g_options.edge_gap_mode = static_cast<int32_t>(RegReadDword(hKey, "EdgeGapMode", static_cast<DWORD>(g_options.edge_gap_mode)));
    g_options.edge_gap_size = RegReadDouble(hKey, "EdgeGapSize", g_options.edge_gap_size);
    g_options.mill_hole_min_diameter = RegReadDouble(hKey, "MillHoleMinDiameter", g_options.mill_hole_min_diameter);

    g_autoExportNci = static_cast<int32_t>(RegReadDword(hKey, "AutoExportNci", 0));
    g_prefixNciByBoard = static_cast<int32_t>(RegReadDword(hKey, "PrefixNciByBoard", 0));
    g_cuttingParams.copper_spindle = static_cast<int32_t>(RegReadDword(hKey, "CutCuSpindle", static_cast<DWORD>(g_cuttingParams.copper_spindle)));
    g_cuttingParams.copper_feed = RegReadDouble(hKey, "CutCuFeed", g_cuttingParams.copper_feed);
    g_cuttingParams.copper_zfeed = RegReadDouble(hKey, "CutCuZFeed", g_cuttingParams.copper_zfeed);
    g_cuttingParams.copper_r = RegReadDouble(hKey, "CutCuR", g_cuttingParams.copper_r);
    g_cuttingParams.copper_zcut = RegReadDouble(hKey, "CutCuZCut", g_cuttingParams.copper_zcut);
    g_cuttingParams.edge_spindle = static_cast<int32_t>(RegReadDword(hKey, "CutEdSpindle", static_cast<DWORD>(g_cuttingParams.edge_spindle)));
    g_cuttingParams.edge_feed = RegReadDouble(hKey, "CutEdFeed", g_cuttingParams.edge_feed);
    g_cuttingParams.edge_zfeed = RegReadDouble(hKey, "CutEdZFeed", g_cuttingParams.edge_zfeed);
    g_cuttingParams.edge_r = RegReadDouble(hKey, "CutEdR", g_cuttingParams.edge_r);
    g_cuttingParams.edge_deep_final = RegReadDouble(hKey, "CutEdDeep", g_cuttingParams.edge_deep_final);
    g_cuttingParams.edge_zstep = RegReadDouble(hKey, "CutEdZStep", g_cuttingParams.edge_zstep);
    g_cuttingParams.drill_spindle = static_cast<int32_t>(RegReadDword(hKey, "CutDrSpindle", static_cast<DWORD>(g_cuttingParams.drill_spindle)));
    g_cuttingParams.drill_feed = RegReadDouble(hKey, "CutDrFeed", g_cuttingParams.drill_feed);
    g_cuttingParams.drill_r = RegReadDouble(hKey, "CutDrR", g_cuttingParams.drill_r);
    g_cuttingParams.drill_z = RegReadDouble(hKey, "CutDrZ", g_cuttingParams.drill_z);
    g_cuttingParams.drill_circle = static_cast<int32_t>(RegReadDword(hKey, "CutDrCircle", static_cast<DWORD>(g_cuttingParams.drill_circle)));

    ::RegCloseKey(hKey);
}

static void SaveOptionsToRegistry(void)
{
    HKEY hKey = NULL;
    if (NCVC_CreateRegKey(g_szModuleName, &hKey) != ERROR_SUCCESS || !hKey) {
        return;
    }

    RegWriteDword(hKey, "MirrorAxis", static_cast<DWORD>(g_options.mirror_axis));
    RegWriteDword(hKey, "IsolationEnabled", static_cast<DWORD>(g_options.isolation_enabled));
    RegWriteDouble(hKey, "ToolDiameter", g_options.tool_diameter);
    RegWriteDword(hKey, "IsolationPasses", static_cast<DWORD>(g_options.isolation_passes));
    RegWriteDouble(hKey, "IsolationOverlap", g_options.isolation_overlap);
    RegWriteDouble(hKey, "SimplifyTolerance", g_options.simplify_tolerance);
    RegWriteDword(hKey, "DrillAsPoints", static_cast<DWORD>(g_options.drill_as_points));
    RegWriteDword(hKey, "AutoOrigin", static_cast<DWORD>(g_options.auto_origin));
    RegWriteDword(hKey, "EdgeCutMode", static_cast<DWORD>(g_options.edge_cut_mode));
    RegWriteDouble(hKey, "EdgeToolDiameter", g_options.edge_tool_diameter);
    RegWriteDouble(hKey, "EdgeMargin", g_options.edge_margin);
    RegWriteDword(hKey, "EdgeGapMode", static_cast<DWORD>(g_options.edge_gap_mode));
    RegWriteDouble(hKey, "EdgeGapSize", g_options.edge_gap_size);
    RegWriteDouble(hKey, "MillHoleMinDiameter", g_options.mill_hole_min_diameter);

    RegWriteDword(hKey, "AutoExportNci", static_cast<DWORD>(g_autoExportNci));
    RegWriteDword(hKey, "PrefixNciByBoard", static_cast<DWORD>(g_prefixNciByBoard));
    RegWriteDword(hKey, "CutCuSpindle", static_cast<DWORD>(g_cuttingParams.copper_spindle));
    RegWriteDouble(hKey, "CutCuFeed", g_cuttingParams.copper_feed);
    RegWriteDouble(hKey, "CutCuZFeed", g_cuttingParams.copper_zfeed);
    RegWriteDouble(hKey, "CutCuR", g_cuttingParams.copper_r);
    RegWriteDouble(hKey, "CutCuZCut", g_cuttingParams.copper_zcut);
    RegWriteDword(hKey, "CutEdSpindle", static_cast<DWORD>(g_cuttingParams.edge_spindle));
    RegWriteDouble(hKey, "CutEdFeed", g_cuttingParams.edge_feed);
    RegWriteDouble(hKey, "CutEdZFeed", g_cuttingParams.edge_zfeed);
    RegWriteDouble(hKey, "CutEdR", g_cuttingParams.edge_r);
    RegWriteDouble(hKey, "CutEdDeep", g_cuttingParams.edge_deep_final);
    RegWriteDouble(hKey, "CutEdZStep", g_cuttingParams.edge_zstep);
    RegWriteDword(hKey, "CutDrSpindle", static_cast<DWORD>(g_cuttingParams.drill_spindle));
    RegWriteDouble(hKey, "CutDrFeed", g_cuttingParams.drill_feed);
    RegWriteDouble(hKey, "CutDrR", g_cuttingParams.drill_r);
    RegWriteDouble(hKey, "CutDrZ", g_cuttingParams.drill_z);
    RegWriteDword(hKey, "CutDrCircle", static_cast<DWORD>(g_cuttingParams.drill_circle));

    ::RegCloseKey(hKey);
}

static void UpdateIsolationControlsState(HWND hDlg)
{
    BOOL enabled = (::IsDlgButtonChecked(hDlg, IDC_CHK_ISOLATION) == BST_CHECKED);
    ::EnableWindow(::GetDlgItem(hDlg, IDC_EDIT_TOOL_DIA), enabled);
    ::EnableWindow(::GetDlgItem(hDlg, IDC_EDIT_PASSES), enabled);
    ::EnableWindow(::GetDlgItem(hDlg, IDC_EDIT_OVERLAP), enabled);
}

static void UpdateEdgeControlsState(HWND hDlg)
{
    int edgeMode = static_cast<int>(::SendMessageA(::GetDlgItem(hDlg, IDC_COMBO_EDGE_MODE), CB_GETCURSEL, 0, 0));
    int gapMode = static_cast<int>(::SendMessageA(::GetDlgItem(hDlg, IDC_COMBO_EDGE_GAP), CB_GETCURSEL, 0, 0));
    BOOL needTool = (edgeMode == RK_EDGE_OUTSIDE || edgeMode == RK_EDGE_INSIDE || gapMode != RK_GAP_NONE);
    BOOL needMargin = (edgeMode != RK_EDGE_RAW);
    BOOL needGapSize = (gapMode != RK_GAP_NONE);

    ::EnableWindow(::GetDlgItem(hDlg, IDC_EDIT_EDGE_TOOL_DIA), needTool);
    ::EnableWindow(::GetDlgItem(hDlg, IDC_EDIT_EDGE_MARGIN), needMargin);
    ::EnableWindow(::GetDlgItem(hDlg, IDC_EDIT_EDGE_GAP_SIZE), needGapSize);
}

static void InitOptionControls(HWND hDlg)
{
    HWND hCombo = ::GetDlgItem(hDlg, IDC_COMBO_MIRROR);
    ::SendMessageA(hCombo, CB_RESETCONTENT, 0, 0);
    ::SendMessageA(hCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("なし"));
    ::SendMessageA(hCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("左右反転 (X反転 / 裏面)"));
    ::SendMessageA(hCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("上下反転 (Y反転)"));

    int sel = g_options.mirror_axis;
    if (sel < 0 || sel > 2) {
        sel = 0;
    }
    ::SendMessageA(hCombo, CB_SETCURSEL, static_cast<WPARAM>(sel), 0);

    ::CheckDlgButton(hDlg, IDC_CHK_ISOLATION, g_options.isolation_enabled ? BST_CHECKED : BST_UNCHECKED);
    ::CheckDlgButton(hDlg, IDC_CHK_DRILL_POINTS, g_options.drill_as_points ? BST_CHECKED : BST_UNCHECKED);
    ::CheckDlgButton(hDlg, IDC_CHK_AUTO_ORIGIN, g_options.auto_origin ? BST_CHECKED : BST_UNCHECKED);

    char buf[64];
    FormatDouble(g_options.tool_diameter, buf, sizeof(buf));
    ::SetDlgItemTextA(hDlg, IDC_EDIT_TOOL_DIA, buf);

    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%d", g_options.isolation_passes);
    ::SetDlgItemTextA(hDlg, IDC_EDIT_PASSES, buf);

    FormatDouble(g_options.isolation_overlap, buf, sizeof(buf));
    ::SetDlgItemTextA(hDlg, IDC_EDIT_OVERLAP, buf);

    FormatDouble(g_options.simplify_tolerance, buf, sizeof(buf));
    ::SetDlgItemTextA(hDlg, IDC_EDIT_SIMPLIFY, buf);

    HWND hEdgeMode = ::GetDlgItem(hDlg, IDC_COMBO_EDGE_MODE);
    ::SendMessageA(hEdgeMode, CB_RESETCONTENT, 0, 0);
    ::SendMessageA(hEdgeMode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("元図形のまま"));
    ::SendMessageA(hEdgeMode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("線上カット"));
    ::SendMessageA(hEdgeMode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("外側カット (基板寸法維持)"));
    ::SendMessageA(hEdgeMode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("内側カット"));
    int edgeSel = g_options.edge_cut_mode;
    if (edgeSel < 0 || edgeSel > 3) {
        edgeSel = 0;
    }
    ::SendMessageA(hEdgeMode, CB_SETCURSEL, static_cast<WPARAM>(edgeSel), 0);

    HWND hEdgeGap = ::GetDlgItem(hDlg, IDC_COMBO_EDGE_GAP);
    ::SendMessageA(hEdgeGap, CB_RESETCONTENT, 0, 0);
    ::SendMessageA(hEdgeGap, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("なし"));
    ::SendMessageA(hEdgeGap, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("上下 2箇所"));
    ::SendMessageA(hEdgeGap, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("左右 2箇所"));
    ::SendMessageA(hEdgeGap, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>("上下左右 4箇所"));
    int gapSel = g_options.edge_gap_mode;
    if (gapSel < 0 || gapSel > 3) {
        gapSel = 0;
    }
    ::SendMessageA(hEdgeGap, CB_SETCURSEL, static_cast<WPARAM>(gapSel), 0);

    FormatDouble(g_options.edge_tool_diameter, buf, sizeof(buf));
    ::SetDlgItemTextA(hDlg, IDC_EDIT_EDGE_TOOL_DIA, buf);

    FormatDouble(g_options.edge_margin, buf, sizeof(buf));
    ::SetDlgItemTextA(hDlg, IDC_EDIT_EDGE_MARGIN, buf);

    FormatDouble(g_options.edge_gap_size, buf, sizeof(buf));
    ::SetDlgItemTextA(hDlg, IDC_EDIT_EDGE_GAP_SIZE, buf);

    FormatDouble(g_options.mill_hole_min_diameter, buf, sizeof(buf));
    ::SetDlgItemTextA(hDlg, IDC_EDIT_MILL_HOLE_DIA, buf);

    ::CheckDlgButton(hDlg, IDC_CHK_AUTO_EXPORT_NCI, g_autoExportNci ? BST_CHECKED : BST_UNCHECKED);

    UpdateIsolationControlsState(hDlg);
    UpdateEdgeControlsState(hDlg);
}

static BOOL ReadDoubleEdit(HWND hDlg, int nID, double& outVal)
{
    char buf[64] = { 0 };
    ::GetDlgItemTextA(hDlg, nID, buf, sizeof(buf));
    char* endPtr = NULL;
    double v = strtod(buf, &endPtr);
    if (endPtr == buf || !std::isfinite(v)) {
        return FALSE;
    }
    while (*endPtr != '\0') {
        if (!std::isspace(static_cast<unsigned char>(*endPtr))) {
            return FALSE;
        }
        ++endPtr;
    }
    outVal = v;
    return TRUE;
}

static BOOL ApplyOptionControls(HWND hDlg)
{
    int sel = static_cast<int>(::SendMessageA(::GetDlgItem(hDlg, IDC_COMBO_MIRROR), CB_GETCURSEL, 0, 0));
    if (sel < 0 || sel > 2) {
        sel = 0;
    }

    BOOL isoEnabled = (::IsDlgButtonChecked(hDlg, IDC_CHK_ISOLATION) == BST_CHECKED);
    double toolDia = g_options.tool_diameter;
    int passes = g_options.isolation_passes;
    double overlap = g_options.isolation_overlap;
    double simplify = g_options.simplify_tolerance;

    double tmpVal = 0.0;
    if (isoEnabled) {
        if (!ReadDoubleEdit(hDlg, IDC_EDIT_TOOL_DIA, toolDia) || toolDia <= 0.0) {
            ::MessageBoxA(hDlg, "ツール径には 0 より大きい数値を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
            return FALSE;
        }
        BOOL okInt = FALSE;
        passes = static_cast<int>(::GetDlgItemInt(hDlg, IDC_EDIT_PASSES, &okInt, TRUE));
        if (!okInt || passes < 1) {
            ::MessageBoxA(hDlg, "周回数には 1 以上の整数を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
            return FALSE;
        }
        if (!ReadDoubleEdit(hDlg, IDC_EDIT_OVERLAP, overlap) || overlap < 0.0 || overlap > 0.8) {
            ::MessageBoxA(hDlg, "オーバーラップは 0.0 から 0.8 の範囲で入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
            return FALSE;
        }
    } else {
        if (ReadDoubleEdit(hDlg, IDC_EDIT_TOOL_DIA, tmpVal) && tmpVal > 0.0) {
            toolDia = tmpVal;
        }
        BOOL okInt = FALSE;
        int tmpPasses = static_cast<int>(::GetDlgItemInt(hDlg, IDC_EDIT_PASSES, &okInt, TRUE));
        if (okInt && tmpPasses >= 1) {
            passes = tmpPasses;
        }
        if (ReadDoubleEdit(hDlg, IDC_EDIT_OVERLAP, tmpVal) && tmpVal >= 0.0 && tmpVal <= 0.8) {
            overlap = tmpVal;
        }
    }

    if (!ReadDoubleEdit(hDlg, IDC_EDIT_SIMPLIFY, simplify) || simplify < 0.0) {
        ::MessageBoxA(hDlg, "線分間引き許容誤差には 0 以上の数値を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }

    int edgeMode = static_cast<int>(::SendMessageA(::GetDlgItem(hDlg, IDC_COMBO_EDGE_MODE), CB_GETCURSEL, 0, 0));
    if (edgeMode < 0 || edgeMode > 3) {
        edgeMode = 0;
    }
    int gapMode = static_cast<int>(::SendMessageA(::GetDlgItem(hDlg, IDC_COMBO_EDGE_GAP), CB_GETCURSEL, 0, 0));
    if (gapMode < 0 || gapMode > 3) {
        gapMode = 0;
    }

    double edgeToolDia = g_options.edge_tool_diameter;
    double edgeMargin = g_options.edge_margin;
    double edgeGapSize = g_options.edge_gap_size;
    double millHoleDia = g_options.mill_hole_min_diameter;
    if (::IsWindowEnabled(::GetDlgItem(hDlg, IDC_EDIT_EDGE_TOOL_DIA))) {
        if (!ReadDoubleEdit(hDlg, IDC_EDIT_EDGE_TOOL_DIA, edgeToolDia) || edgeToolDia <= 0.0) {
            ::MessageBoxA(hDlg, "外形ツール径には 0 より大きい数値を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
            return FALSE;
        }
    } else if (ReadDoubleEdit(hDlg, IDC_EDIT_EDGE_TOOL_DIA, tmpVal) && tmpVal > 0.0) {
        edgeToolDia = tmpVal;
    }

    if (::IsWindowEnabled(::GetDlgItem(hDlg, IDC_EDIT_EDGE_MARGIN))) {
        if (!ReadDoubleEdit(hDlg, IDC_EDIT_EDGE_MARGIN, edgeMargin) || edgeMargin < 0.0) {
            ::MessageBoxA(hDlg, "外形マージンには 0 以上の数値を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
            return FALSE;
        }
    } else if (ReadDoubleEdit(hDlg, IDC_EDIT_EDGE_MARGIN, tmpVal) && tmpVal >= 0.0) {
        edgeMargin = tmpVal;
    }

    if (::IsWindowEnabled(::GetDlgItem(hDlg, IDC_EDIT_EDGE_GAP_SIZE))) {
        if (!ReadDoubleEdit(hDlg, IDC_EDIT_EDGE_GAP_SIZE, edgeGapSize) || edgeGapSize < 0.0) {
            ::MessageBoxA(hDlg, "保持タブ幅には 0 以上の数値を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
            return FALSE;
        }
    } else if (ReadDoubleEdit(hDlg, IDC_EDIT_EDGE_GAP_SIZE, tmpVal) && tmpVal >= 0.0) {
        edgeGapSize = tmpVal;
    }

    g_options.mirror_axis = sel;
    g_options.isolation_enabled = isoEnabled ? 1 : 0;
    g_options.tool_diameter = toolDia;
    g_options.isolation_passes = passes;
    g_options.isolation_overlap = overlap;
    g_options.simplify_tolerance = simplify;
    g_options.drill_as_points = (::IsDlgButtonChecked(hDlg, IDC_CHK_DRILL_POINTS) == BST_CHECKED) ? 1 : 0;
    g_options.auto_origin = (::IsDlgButtonChecked(hDlg, IDC_CHK_AUTO_ORIGIN) == BST_CHECKED) ? 1 : 0;
    g_options.edge_cut_mode = edgeMode;
    g_options.edge_tool_diameter = edgeToolDia;
    g_options.edge_margin = edgeMargin;
    g_options.edge_gap_mode = gapMode;
    if (!ReadDoubleEdit(hDlg, IDC_EDIT_MILL_HOLE_DIA, millHoleDia) || millHoleDia < 0.0) {
        ::MessageBoxA(hDlg, "大径穴エンドミル化しきい値には 0 以上の数値を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }

    g_options.edge_gap_size = edgeGapSize;
    g_options.mill_hole_min_diameter = millHoleDia;
    g_autoExportNci = (::IsDlgButtonChecked(hDlg, IDC_CHK_AUTO_EXPORT_NCI) == BST_CHECKED) ? 1 : 0;
    return TRUE;
}

static void InitCuttingControls(HWND hDlg, const RkCuttingParams& p)
{
    char buf[64];
    auto setDbl = [&](int id, double v) {
        FormatDouble(v, buf, sizeof(buf));
        ::SetDlgItemTextA(hDlg, id, buf);
    };
    auto setInt = [&](int id, int v) {
        _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%d", v);
        ::SetDlgItemTextA(hDlg, id, buf);
    };

    setInt(IDC_EDIT_CU_SPINDLE, p.copper_spindle);
    setDbl(IDC_EDIT_CU_FEED, p.copper_feed);
    setDbl(IDC_EDIT_CU_ZFEED, p.copper_zfeed);
    setDbl(IDC_EDIT_CU_R, p.copper_r);
    setDbl(IDC_EDIT_CU_ZCUT, p.copper_zcut);

    setInt(IDC_EDIT_ED_SPINDLE, p.edge_spindle);
    setDbl(IDC_EDIT_ED_FEED, p.edge_feed);
    setDbl(IDC_EDIT_ED_ZFEED, p.edge_zfeed);
    setDbl(IDC_EDIT_ED_R, p.edge_r);
    setDbl(IDC_EDIT_ED_DEEP, p.edge_deep_final);
    setDbl(IDC_EDIT_ED_ZSTEP, p.edge_zstep);

    setInt(IDC_EDIT_DR_SPINDLE, p.drill_spindle);
    setDbl(IDC_EDIT_DR_FEED, p.drill_feed);
    setDbl(IDC_EDIT_DR_R, p.drill_r);
    setDbl(IDC_EDIT_DR_Z, p.drill_z);
    ::CheckDlgButton(hDlg, IDC_CHK_DR_CIRCLE, p.drill_circle ? BST_CHECKED : BST_UNCHECKED);
    ::CheckDlgButton(hDlg, IDC_CHK_PREFIX_NCI, g_prefixNciByBoard ? BST_CHECKED : BST_UNCHECKED);
}

static BOOL ApplyCuttingControls(HWND hDlg)
{
    RkCuttingParams p = g_cuttingParams;
    BOOL ok = FALSE;

    int cuSp = static_cast<int>(::GetDlgItemInt(hDlg, IDC_EDIT_CU_SPINDLE, &ok, TRUE));
    if (!ok || cuSp <= 0) {
        ::MessageBoxA(hDlg, "銅箔の回転数には正の整数を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    int edSp = static_cast<int>(::GetDlgItemInt(hDlg, IDC_EDIT_ED_SPINDLE, &ok, TRUE));
    if (!ok || edSp <= 0) {
        ::MessageBoxA(hDlg, "外形の回転数には正の整数を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    int drSp = static_cast<int>(::GetDlgItemInt(hDlg, IDC_EDIT_DR_SPINDLE, &ok, TRUE));
    if (!ok || drSp <= 0) {
        ::MessageBoxA(hDlg, "ドリルの回転数には正の整数を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }

    p.copper_spindle = cuSp;
    p.edge_spindle = edSp;
    p.drill_spindle = drSp;

    if (!ReadDoubleEdit(hDlg, IDC_EDIT_CU_FEED, p.copper_feed) || p.copper_feed <= 0.0 ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_CU_ZFEED, p.copper_zfeed) || p.copper_zfeed <= 0.0 ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_CU_R, p.copper_r) ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_CU_ZCUT, p.copper_zcut) || p.copper_zcut > 0.0 ||
        p.copper_r <= p.copper_zcut) {
        ::MessageBoxA(hDlg, "銅箔の送り速度は正の値、切り込み Z は 0 以下かつ R 点より小さく入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    if (!ReadDoubleEdit(hDlg, IDC_EDIT_ED_FEED, p.edge_feed) || p.edge_feed <= 0.0 ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_ED_ZFEED, p.edge_zfeed) || p.edge_zfeed <= 0.0 ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_ED_R, p.edge_r) ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_ED_DEEP, p.edge_deep_final) || p.edge_deep_final >= 0.0 ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_ED_ZSTEP, p.edge_zstep) || p.edge_zstep >= 0.0 ||
        p.edge_r <= p.edge_deep_final) {
        ::MessageBoxA(hDlg, "外形の送り速度は正の値、最終 Z とステップ Z は負の値かつ R 点より小さく入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    if (!ReadDoubleEdit(hDlg, IDC_EDIT_DR_FEED, p.drill_feed) || p.drill_feed <= 0.0 ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_DR_R, p.drill_r) ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_DR_Z, p.drill_z) || p.drill_z >= 0.0 ||
        p.drill_r <= p.drill_z) {
        ::MessageBoxA(hDlg, "ドリルの Z 送りは正の値、穴深さ Z は負の値かつ R 点より小さく入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }

    p.drill_circle = (::IsDlgButtonChecked(hDlg, IDC_CHK_DR_CIRCLE) == BST_CHECKED) ? 1 : 0;
    g_cuttingParams = p;
    g_prefixNciByBoard = (::IsDlgButtonChecked(hDlg, IDC_CHK_PREFIX_NCI) == BST_CHECKED) ? 1 : 0;
    return TRUE;
}

static BOOL ExportNciFilesToFolder(
    HWND hOwner,
    const std::wstring& dir,
    const std::wstring& nclName,
    const std::wstring& filePrefix,
    const std::vector<std::string>& layers
)
{
    std::string dirUtf8;
    std::string nclUtf8;
    std::string prefixUtf8;
    if (!ConvertWideToUtf8(dir.c_str(), dirUtf8) ||
        !ConvertWideToUtf8(nclName.c_str(), nclUtf8) ||
        !ConvertWideToUtf8(filePrefix.c_str(), prefixUtf8)) {
        ::MessageBoxA(hOwner, "出力先パスの文字コード変換に失敗しました。", "ReadKiCad", MB_OK | MB_ICONSTOP);
        return FALSE;
    }

    std::vector<std::string> layersUtf8;
    layersUtf8.reserve(layers.size());
    for (size_t i = 0; i < layers.size(); ++i) {
        std::string u8;
        if (ConvertAcpToUtf8(layers[i].c_str(), u8)) {
            layersUtf8.push_back(u8);
        }
    }
    std::vector<const char*> layerPtrs;
    layerPtrs.reserve(layersUtf8.size());
    for (size_t i = 0; i < layersUtf8.size(); ++i) {
        layerPtrs.push_back(layersUtf8[i].c_str());
    }

    char errBuf[512] = { 0 };
    if (!rk_export_nci_files_ex(
            dirUtf8.c_str(),
            nclUtf8.c_str(),
            prefixUtf8.c_str(),
            layerPtrs.empty() ? NULL : layerPtrs.data(),
            layerPtrs.size(),
            &g_cuttingParams,
            errBuf,
            sizeof(errBuf))) {
        std::wstring errWide;
        const wchar_t* dispErr = L".nci / .ncl ファイルの書き出しに失敗しました。";
        if (errBuf[0] != '\0') {
            if (ConvertUtf8ToWide(errBuf, errWide)) {
                dispErr = errWide.c_str();
            }
        }
        ::MessageBoxW(hOwner, dispErr, L"ReadKiCad", MB_OK | MB_ICONSTOP);
        return FALSE;
    }
    return TRUE;
}

static INT_PTR CALLBACK CuttingDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
    UNREFERENCED_PARAMETER(lParam);
    switch (msg) {
    case WM_INITDIALOG:
        InitCuttingControls(hDlg, g_cuttingParams);
        return TRUE;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_BTN_RESET_CUTTING:
            InitCuttingControls(hDlg, rk_default_cutting_params());
            ::CheckDlgButton(hDlg, IDC_CHK_PREFIX_NCI, BST_UNCHECKED);
            return TRUE;

        case IDC_BTN_EXPORT_NCI: {
            if (!ApplyCuttingControls(hDlg)) {
                return TRUE;
            }
            SaveOptionsToRegistry();

            wchar_t szOut[32768] = L"pcb_layers.ncl";
            OPENFILENAMEW ofn;
            ::ZeroMemory(&ofn, sizeof(ofn));
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hDlg;
            ofn.lpstrFilter = L"NCVC Layer File (*.ncl)\0*.ncl\0All Files (*.*)\0*.*\0\0";
            ofn.lpstrFile = szOut;
            ofn.nMaxFile = static_cast<DWORD>(SIZEOF(szOut));
            ofn.lpstrInitialDir = g_lastDir.empty() ? NULL : g_lastDir.c_str();
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
            ofn.lpstrDefExt = L"ncl";

            if (::GetSaveFileNameW(&ofn)) {
                std::wstring fullOut(szOut);
                std::wstring dirPath = ExtractDirectoryPath(fullOut);
                size_t slashPos = fullOut.find_last_of(L"\\/");
                std::wstring fileName = (slashPos == std::wstring::npos) ? fullOut : fullOut.substr(slashPos + 1);
                if (!dirPath.empty()) {
                    g_lastDir = dirPath;
                }
                std::vector<std::string> emptyLayers;
                if (ExportNciFilesToFolder(hDlg, dirPath, fileName, L"", emptyLayers)) {
                    ::MessageBoxA(
                        hDlg,
                        "pcb_copper.nci / pcb_edge.nci / pcb_drill.nci と .ncl を書き出しました。",
                        "ReadKiCad",
                        MB_OK | MB_ICONINFORMATION
                    );
                }
            }
            return TRUE;
        }

        case IDOK:
            if (!ApplyCuttingControls(hDlg)) {
                return TRUE;
            }
            SaveOptionsToRegistry();
            ::EndDialog(hDlg, IDOK);
            return TRUE;

        case IDCANCEL:
            ::EndDialog(hDlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static std::wstring GetDialogText(HWND hDlg, int controlId)
{
    HWND hControl = ::GetDlgItem(hDlg, controlId);
    int textLen = ::GetWindowTextLengthW(hControl);
    std::vector<wchar_t> text(static_cast<size_t>(textLen) + 1);
    int copied = ::GetDlgItemTextW(hDlg, controlId, text.data(), static_cast<int>(text.size()));
    return std::wstring(text.data(), static_cast<size_t>(copied));
}

static void AutoFillCompanionFiles(HWND hDlg, const std::wstring& selectedPath)
{
    std::wstring dir = ExtractDirectoryPath(selectedPath);
    if (dir.empty()) {
        return;
    }
    std::wstring prefix = ExtractBoardPrefix(selectedPath);
    std::wstring lowerPrefix = ToLowerAscii(prefix);

    std::wstring searchPattern = dir;
    if (searchPattern.back() != L'\\' && searchPattern.back() != L'/') {
        searchPattern.push_back(L'\\');
    }
    std::wstring dirWithSlash = searchPattern;
    searchPattern += L"*.*";

    std::wstring curCopper = GetDialogText(hDlg, IDC_EDIT_COPPER);
    std::wstring curEdge = GetDialogText(hDlg, IDC_EDIT_EDGE);
    std::wstring curPth = GetDialogText(hDlg, IDC_EDIT_DRILL);
    std::wstring curNpth = GetDialogText(hDlg, IDC_EDIT_DRILL_NPTH);

    std::wstring bestCopper;
    std::wstring bestEdge;
    std::wstring bestPth;
    std::wstring bestNpth;
    int bestCopperScore = -1;

    // 同じフォルダの .gbrjob があれば対象ファイルと基板厚を優先取得する
    {
        std::wstring jobPattern = dirWithSlash + L"*.gbrjob";
        WIN32_FIND_DATAW jfd;
        HANDLE hJob = ::FindFirstFileW(jobPattern.c_str(), &jfd);
        if (hJob != INVALID_HANDLE_VALUE) {
            std::wstring jobPath = dirWithSlash + jfd.cFileName;
            ::FindClose(hJob);
            std::string jobUtf8;
            if (ConvertWideToUtf8(jobPath.c_str(), jobUtf8)) {
                RkGbrJobInfo jobInfo;
                char jobErr[256] = { 0 };
                if (rk_parse_gbrjob(jobUtf8.c_str(), &jobInfo, jobErr, sizeof(jobErr))) {
                    std::wstring w;
                    if (jobInfo.copper_bottom[0] != '\0' && ConvertUtf8ToWide(jobInfo.copper_bottom, w)) {
                        bestCopper = dirWithSlash + w;
                        bestCopperScore = 100;
                    } else if (jobInfo.copper_top[0] != '\0' && ConvertUtf8ToWide(jobInfo.copper_top, w)) {
                        bestCopper = dirWithSlash + w;
                        bestCopperScore = 90;
                    }
                    if (jobInfo.profile[0] != '\0' && ConvertUtf8ToWide(jobInfo.profile, w)) {
                        bestEdge = dirWithSlash + w;
                    }
                    if (jobInfo.has_board_thickness && jobInfo.board_thickness_mm > 0.0) {
                        wchar_t msg[256];
                        ::swprintf_s(
                            msg,
                            L".gbrjob から基板厚 %.2f mm を検出しました。\n外形加工の最終 Z 座標 (例: -%.2f mm) を「切削条件設定 (.nci)...」で確認・調整してください。",
                            jobInfo.board_thickness_mm,
                            jobInfo.board_thickness_mm + 0.1
                        );
                        ::MessageBoxW(hDlg, msg, L"ReadKiCad", MB_OK | MB_ICONINFORMATION);
                    }
                }
            }
        }
    }

    WIN32_FIND_DATAW fd;
    HANDLE hFind = ::FindFirstFileW(searchPattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return;
    }

    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        std::wstring name(fd.cFileName);
        std::wstring lower = ToLowerAscii(name);
        if (!lowerPrefix.empty() &&
            (lower.size() < lowerPrefix.size() ||
            ::CompareStringOrdinal(
                lower.c_str(),
                static_cast<int>(lowerPrefix.size()),
                lowerPrefix.c_str(),
                static_cast<int>(lowerPrefix.size()),
                TRUE
            ) != CSTR_EQUAL)) {
            continue;
        }

        size_t dot = lower.find_last_of(L'.');
        std::wstring ext = (dot == std::wstring::npos) ? L"" : lower.substr(dot + 1);
        std::wstring full = dirWithSlash + name;

        if (ext == L"drl" || ext == L"xln" || ext == L"exc") {
            if (lower.find(L"npth") != std::wstring::npos) {
                if (bestNpth.empty()) {
                    bestNpth = full;
                }
            } else {
                if (bestPth.empty()) {
                    bestPth = full;
                }
            }
        } else if (ext == L"gbr" || ext == L"gbl" || ext == L"gtl" || ext == L"gm1" || ext == L"gko") {
            bool isEdge =
                (lower.find(L"edge_cuts") != std::wstring::npos ||
                 lower.find(L"edge.cuts") != std::wstring::npos ||
                 lower.find(L"outline") != std::wstring::npos ||
                 lower.find(L"boardoutline") != std::wstring::npos ||
                 lower.find(L"profile") != std::wstring::npos ||
                 ext == L"gm1" || ext == L"gko");
            if (isEdge) {
                if (bestEdge.empty()) {
                    bestEdge = full;
                }
            } else {
                int score = -1;
                if (lower.find(L"b_cu") != std::wstring::npos || lower.find(L"b.cu") != std::wstring::npos ||
                    lower.find(L"cubottom") != std::wstring::npos || ext == L"gbl") {
                    score = 3;
                } else if (lower.find(L"f_cu") != std::wstring::npos || lower.find(L"f.cu") != std::wstring::npos ||
                           lower.find(L"cutop") != std::wstring::npos || ext == L"gtl") {
                    score = 2;
                }
                if (score > bestCopperScore) {
                    bestCopperScore = score;
                    bestCopper = full;
                }
            }
        }
    } while (::FindNextFileW(hFind, &fd));

    ::FindClose(hFind);

    if (curCopper.empty() && !bestCopper.empty()) {
        ::SetDlgItemTextW(hDlg, IDC_EDIT_COPPER, bestCopper.c_str());
    }
    if (curEdge.empty() && !bestEdge.empty()) {
        ::SetDlgItemTextW(hDlg, IDC_EDIT_EDGE, bestEdge.c_str());
    }
    if (curPth.empty() && !bestPth.empty()) {
        ::SetDlgItemTextW(hDlg, IDC_EDIT_DRILL, bestPth.c_str());
    }
    if (curNpth.empty() && !bestNpth.empty()) {
        ::SetDlgItemTextW(hDlg, IDC_EDIT_DRILL_NPTH, bestNpth.c_str());
    }
}

static void BrowseFileToEdit(HWND hDlg, int editId, const wchar_t* filter, const wchar_t* defExt)
{
    std::vector<wchar_t> szFile(32768, L'\0');
    std::wstring curPath = GetDialogText(hDlg, editId);
    size_t copyLen = (std::min)(curPath.size(), szFile.size() - 1);
    std::copy(curPath.begin(), curPath.begin() + copyLen, szFile.begin());

    OPENFILENAMEW ofn;
    ::ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hDlg;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = szFile.data();
    ofn.nMaxFile = static_cast<DWORD>(szFile.size());
    ofn.lpstrInitialDir = (curPath.empty() && !g_lastDir.empty()) ? g_lastDir.c_str() : NULL;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    ofn.lpstrDefExt = defExt;

    if (::GetOpenFileNameW(&ofn)) {
        std::wstring selectedPath(szFile.data());
        ::SetDlgItemTextW(hDlg, editId, selectedPath.c_str());
        std::wstring dir = ExtractDirectoryPath(selectedPath);
        if (!dir.empty()) {
            g_lastDir = dir;
        }
        AutoFillCompanionFiles(hDlg, selectedPath);
    }
}

static void PreviewBatchInputs(HWND hDlg)
{
    std::wstring copper = GetDialogText(hDlg, IDC_EDIT_COPPER);
    std::wstring edge = GetDialogText(hDlg, IDC_EDIT_EDGE);
    std::wstring drillPth = GetDialogText(hDlg, IDC_EDIT_DRILL);
    std::wstring drillNpth = GetDialogText(hDlg, IDC_EDIT_DRILL_NPTH);

    if (copper.empty() && edge.empty() && drillPth.empty() && drillNpth.empty()) {
        ::MessageBoxA(hDlg, "少なくとも1つのファイルを選択してください。", "ReadKiCad - プレビュー", MB_OK | MB_ICONWARNING);
        return;
    }
    if (!ApplyOptionControls(hDlg)) {
        return;
    }

    std::vector<std::wstring> paths;
    std::vector<int32_t> kinds;
    if (!copper.empty()) { paths.push_back(copper); kinds.push_back(RK_FILE_COPPER); }
    if (!edge.empty()) { paths.push_back(edge); kinds.push_back(RK_FILE_EDGE); }
    if (!drillPth.empty()) { paths.push_back(drillPth); kinds.push_back(RK_FILE_DRILL); }
    if (!drillNpth.empty()) { paths.push_back(drillNpth); kinds.push_back(RK_FILE_DRILL); }

    std::vector<std::string> utf8Paths;
    utf8Paths.reserve(paths.size());
    for (const auto& p : paths) {
        std::string u8;
        if (!ConvertWideToUtf8(p.c_str(), u8)) {
            ::MessageBoxA(hDlg, "ファイルパスの文字コード変換に失敗しました。", "ReadKiCad - プレビュー", MB_OK | MB_ICONSTOP);
            return;
        }
        utf8Paths.push_back(u8);
    }

    std::vector<RkInputFile> rkInputs;
    rkInputs.reserve(paths.size());
    for (size_t i = 0; i < paths.size(); ++i) {
        RkInputFile item;
        item.path_utf8 = utf8Paths[i].c_str();
        item.kind = kinds[i];
        rkInputs.push_back(item);
    }

    RkDocument doc;
    ::ZeroMemory(&doc, sizeof(doc));
    char errBuf[512] = { 0 };
    if (!rk_load_inputs(rkInputs.data(), rkInputs.size(), &g_options, &doc, errBuf, sizeof(errBuf))) {
        std::wstring errWide;
        const wchar_t* dispErr = L"KiCad ファイルの検証に失敗しました。";
        if (errBuf[0] != '\0' && ConvertUtf8ToWide(errBuf, errWide)) {
            dispErr = errWide.c_str();
        }
        ::MessageBoxW(hDlg, dispErr, L"ReadKiCad - プレビュー", MB_OK | MB_ICONSTOP);
        return;
    }

    std::vector<std::string> layers;
    std::vector<size_t> counts;
    bool hasEdge = false;
    for (size_t i = 0; i < doc.count; ++i) {
        std::string lname(doc.primitives[i].layer);
        if (lname == "Edge_Cuts") {
            hasEdge = true;
        }
        bool found = false;
        for (size_t j = 0; j < layers.size(); ++j) {
            if (layers[j] == lname) {
                counts[j]++;
                found = true;
                break;
            }
        }
        if (!found) {
            layers.push_back(lname);
            counts.push_back(1);
        }
    }

    std::wstring warningsWide;
    if (doc.warnings_utf8 != nullptr && doc.warnings_utf8[0] != '\0') {
        ConvertUtf8ToWide(doc.warnings_utf8, warningsWide);
    }

    std::wstring msg = L"【変換プレビュー・検証結果】\n";
    wchar_t lineBuf[256];
    ::swprintf_s(lineBuf, L"総プリミティブ数: %zu\n", doc.count);
    msg += lineBuf;
    if (doc.has_origin) {
        ::swprintf_s(lineBuf, L"原点: (%.3f, %.3f) mm\n", doc.origin_x, doc.origin_y);
        msg += lineBuf;
    }
    msg += L"\n対象レイヤ:\n";
    for (size_t i = 0; i < layers.size(); ++i) {
        std::wstring wl;
        ConvertUtf8ToWide(layers[i].c_str(), wl);
        ::swprintf_s(lineBuf, L"  - %s (%zu 要素)\n", wl.c_str(), counts[i]);
        msg += lineBuf;
    }

    bool hasWarn = false;
    if (!hasEdge) {
        hasWarn = true;
        msg += L"\n[注意] 外形 (Edge_Cuts) が検出されませんでした。\n";
    }
    if (!warningsWide.empty()) {
        hasWarn = true;
        msg += L"\n[警告]\n" + warningsWide + L"\n";
    }

    rk_free_document(&doc);
    ::MessageBoxW(
        hDlg,
        msg.c_str(),
        L"ReadKiCad - プレビュー",
        MB_OK | (hasWarn ? MB_ICONWARNING : MB_ICONINFORMATION)
    );
}

static INT_PTR CALLBACK ImportDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
    UNREFERENCED_PARAMETER(lParam);
    switch (msg) {
    case WM_INITDIALOG:
        InitOptionControls(hDlg);
        return TRUE;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_BTN_BROWSE_COPPER:
            BrowseFileToEdit(
                hDlg,
                IDC_EDIT_COPPER,
                L"Gerber Files (*.gbr;*.gbl;*.gtl)\0*.gbr;*.gbl;*.gtl\0All Files (*.*)\0*.*\0\0",
                L"gbr"
            );
            return TRUE;

        case IDC_BTN_BROWSE_EDGE:
            BrowseFileToEdit(
                hDlg,
                IDC_EDIT_EDGE,
                L"Edge Cuts Gerber (*.gbr;*.gm1;*.gko)\0*.gbr;*.gm1;*.gko\0All Files (*.*)\0*.*\0\0",
                L"gbr"
            );
            return TRUE;

        case IDC_BTN_BROWSE_DRILL:
            BrowseFileToEdit(
                hDlg,
                IDC_EDIT_DRILL,
                L"Excellon Drill (*.drl;*.xln;*.exc)\0*.drl;*.xln;*.exc\0All Files (*.*)\0*.*\0\0",
                L"drl"
            );
            return TRUE;

        case IDC_BTN_BROWSE_DRILL_NPTH:
            BrowseFileToEdit(
                hDlg,
                IDC_EDIT_DRILL_NPTH,
                L"Excellon Drill (*.drl;*.xln;*.exc)\0*.drl;*.xln;*.exc\0All Files (*.*)\0*.*\0\0",
                L"drl"
            );
            return TRUE;

        case IDC_CHK_ISOLATION:
            UpdateIsolationControlsState(hDlg);
            return TRUE;

        case IDC_COMBO_EDGE_MODE:
        case IDC_COMBO_EDGE_GAP:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                UpdateEdgeControlsState(hDlg);
            }
            return TRUE;

        case IDC_BTN_CUTTING_PARAMS:
            ::DialogBoxParamA(g_hModule, MAKEINTRESOURCEA(IDD_CUTTING_PARAMS), hDlg, CuttingDlgProc, 0);
            return TRUE;

        case IDC_BTN_PREVIEW:
            PreviewBatchInputs(hDlg);
            return TRUE;

        case IDC_BTN_PRESET_SAVE:
            SavePresetWithDialog(hDlg);
            return TRUE;

        case IDC_BTN_PRESET_LOAD:
            LoadPresetWithDialog(hDlg);
            return TRUE;

        case IDOK: {
            std::wstring copper = GetDialogText(hDlg, IDC_EDIT_COPPER);
            std::wstring edge = GetDialogText(hDlg, IDC_EDIT_EDGE);
            std::wstring drillPth = GetDialogText(hDlg, IDC_EDIT_DRILL);
            std::wstring drillNpth = GetDialogText(hDlg, IDC_EDIT_DRILL_NPTH);

            if (copper.empty() && edge.empty() && drillPth.empty() && drillNpth.empty()) {
                ::MessageBoxA(hDlg, "少なくとも1つのファイルを選択してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
                return TRUE;
            }
            if (!ApplyOptionControls(hDlg)) {
                return TRUE;
            }
            SaveOptionsToRegistry();

            g_pendingBatchInputs.clear();
            if (!copper.empty()) {
                g_pendingBatchInputs.push_back(PendingInput{ copper, RK_FILE_COPPER });
            }
            if (!drillPth.empty()) {
                g_pendingBatchInputs.push_back(PendingInput{ drillPth, RK_FILE_DRILL });
            }
            if (!drillNpth.empty()) {
                g_pendingBatchInputs.push_back(PendingInput{ drillNpth, RK_FILE_DRILL });
            }
            if (!edge.empty()) {
                g_pendingBatchInputs.push_back(PendingInput{ edge, RK_FILE_EDGE });
            }

            ::EndDialog(hDlg, IDOK);
            return TRUE;
        }

        case IDCANCEL:
            ::EndDialog(hDlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static bool ParsePresetInt(const std::string& val, int32_t& out)
{
    if (val.empty()) return false;
    errno = 0;
    char* end = nullptr;
    long v = std::strtol(val.c_str(), &end, 10);
    if (errno == ERANGE || end == val.c_str() || *end != '\0' || v < INT32_MIN || v > INT32_MAX) {
        return false;
    }
    out = static_cast<int32_t>(v);
    return true;
}

static bool ParsePresetDouble(const std::string& val, double& out)
{
    if (val.empty()) return false;
    char* end = nullptr;
    double v = std::strtod(val.c_str(), &end);
    if (end == val.c_str() || *end != '\0' || !std::isfinite(v)) return false;
    out = v;
    return true;
}

static void SavePresetWithDialog(HWND hDlg)
{
    if (!ApplyOptionControls(hDlg)) {
        return;
    }
    wchar_t fileBuf[MAX_PATH] = L"ReadKiCad_preset.rkpreset";
    OPENFILENAMEW ofn;
    ::ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hDlg;
    ofn.lpstrFilter = L"ReadKiCad プリセット (*.rkpreset)\0*.rkpreset\0すべてのファイル (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"rkpreset";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!::GetSaveFileNameW(&ofn)) {
        return;
    }

    char buf[4096];
    int len = ::snprintf(
        buf, sizeof(buf),
        "[ReadKiCadPreset]\r\n"
        "Version=1\r\n"
        "MirrorAxis=%d\r\n"
        "IsolationEnabled=%d\r\n"
        "ToolDiameter=%.6g\r\n"
        "IsolationPasses=%d\r\n"
        "IsolationOverlap=%.6g\r\n"
        "SimplifyTolerance=%.6g\r\n"
        "DrillAsPoints=%d\r\n"
        "AutoOrigin=%d\r\n"
        "EdgeCutMode=%d\r\n"
        "EdgeToolDiameter=%.6g\r\n"
        "EdgeMargin=%.6g\r\n"
        "EdgeGapMode=%d\r\n"
        "EdgeGapSize=%.6g\r\n"
        "MillHoleMinDiameter=%.6g\r\n"
        "AutoExportNci=%d\r\n"
        "PrefixNciByBoard=%d\r\n"
        "CutCuSpindle=%d\r\n"
        "CutCuFeed=%.6g\r\n"
        "CutCuZFeed=%.6g\r\n"
        "CutCuR=%.6g\r\n"
        "CutCuZCut=%.6g\r\n"
        "CutEdSpindle=%d\r\n"
        "CutEdFeed=%.6g\r\n"
        "CutEdZFeed=%.6g\r\n"
        "CutEdR=%.6g\r\n"
        "CutEdDeepFinal=%.6g\r\n"
        "CutEdZStep=%.6g\r\n"
        "CutDrSpindle=%d\r\n"
        "CutDrFeed=%.6g\r\n"
        "CutDrR=%.6g\r\n"
        "CutDrZ=%.6g\r\n"
        "CutDrCircle=%d\r\n",
        g_options.mirror_axis, g_options.isolation_enabled, g_options.tool_diameter,
        g_options.isolation_passes, g_options.isolation_overlap, g_options.simplify_tolerance,
        g_options.drill_as_points, g_options.auto_origin, g_options.edge_cut_mode,
        g_options.edge_tool_diameter, g_options.edge_margin, g_options.edge_gap_mode,
        g_options.edge_gap_size, g_options.mill_hole_min_diameter,
        g_autoExportNci, g_prefixNciByBoard,
        g_cuttingParams.copper_spindle, g_cuttingParams.copper_feed, g_cuttingParams.copper_zfeed,
        g_cuttingParams.copper_r, g_cuttingParams.copper_zcut,
        g_cuttingParams.edge_spindle, g_cuttingParams.edge_feed, g_cuttingParams.edge_zfeed,
        g_cuttingParams.edge_r, g_cuttingParams.edge_deep_final, g_cuttingParams.edge_zstep,
        g_cuttingParams.drill_spindle, g_cuttingParams.drill_feed, g_cuttingParams.drill_r,
        g_cuttingParams.drill_z, g_cuttingParams.drill_circle
    );
    if (len <= 0 || len >= static_cast<int>(sizeof(buf))) {
        ::MessageBoxA(hDlg, "プリセットの生成に失敗しました。", "ReadKiCad", MB_OK | MB_ICONSTOP);
        return;
    }

    HANDLE hFile = ::CreateFileW(fileBuf, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        ::MessageBoxA(hDlg, "プリセットファイルの作成に失敗しました。", "ReadKiCad", MB_OK | MB_ICONSTOP);
        return;
    }
    DWORD written = 0;
    BOOL ok = ::WriteFile(hFile, buf, static_cast<DWORD>(len), &written, nullptr);
    ::CloseHandle(hFile);
    if (!ok || written != static_cast<DWORD>(len)) {
        ::MessageBoxA(hDlg, "プリセットファイルの書き込みに失敗しました。", "ReadKiCad", MB_OK | MB_ICONSTOP);
        return;
    }
    ::MessageBoxA(hDlg, "プリセットを保存しました。", "ReadKiCad", MB_OK | MB_ICONINFORMATION);
}

static void LoadPresetWithDialog(HWND hDlg)
{
    wchar_t fileBuf[MAX_PATH] = L"";
    OPENFILENAMEW ofn;
    ::ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hDlg;
    ofn.lpstrFilter = L"ReadKiCad プリセット (*.rkpreset)\0*.rkpreset\0すべてのファイル (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!::GetOpenFileNameW(&ofn)) {
        return;
    }

    HANDLE hFile = ::CreateFileW(fileBuf, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        ::MessageBoxA(hDlg, "プリセットファイルを開けませんでした。", "ReadKiCad", MB_OK | MB_ICONSTOP);
        return;
    }
    DWORD fileSize = ::GetFileSize(hFile, nullptr);
    if (fileSize == INVALID_FILE_SIZE || fileSize == 0 || fileSize > 65536) {
        ::CloseHandle(hFile);
        ::MessageBoxA(hDlg, "プリセットファイルのサイズが不正です。", "ReadKiCad", MB_OK | MB_ICONSTOP);
        return;
    }
    std::string content(fileSize, '\0');
    DWORD readBytes = 0;
    BOOL ok = ::ReadFile(hFile, &content[0], fileSize, &readBytes, nullptr);
    ::CloseHandle(hFile);
    if (!ok || readBytes != fileSize) {
        ::MessageBoxA(hDlg, "プリセットファイルの読み込みに失敗しました。", "ReadKiCad", MB_OK | MB_ICONSTOP);
        return;
    }

    RkOptions newOpts = g_options;
    RkCuttingParams newCut = g_cuttingParams;
    int32_t newAutoExport = g_autoExportNci;
    int32_t newPrefix = g_prefixNciByBoard;
    bool hasHeader = false;
    bool hasVersion = false;

    size_t pos = 0;
    while (pos < content.size()) {
        size_t next = content.find('\n', pos);
        std::string line = (next == std::string::npos) ? content.substr(pos) : content.substr(pos, next - pos);
        pos = (next == std::string::npos) ? content.size() : next + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
        size_t start = 0;
        while (start < line.size() && (line[start] == ' ' || line[start] == '\t')) start++;
        line = line.substr(start);
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;
        if (line == "[ReadKiCadPreset]") {
            hasHeader = true;
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) {
            ::MessageBoxA(hDlg, "プリセットの書式が不正です ('=' が見つかりません)。", "ReadKiCad", MB_OK | MB_ICONSTOP);
            return;
        }
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        int32_t iv = 0;
        double dv = 0.0;

        if (key == "Version") {
            if (!ParsePresetInt(val, iv) || iv != 1) {
                ::MessageBoxA(hDlg, "未対応のプリセットバージョンです。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            hasVersion = true;
        } else if (key == "MirrorAxis") {
            if (!ParsePresetInt(val, iv) || iv < 0 || iv > 2) {
                ::MessageBoxA(hDlg, "MirrorAxis の値が範囲外です (0〜2)。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.mirror_axis = iv;
        } else if (key == "IsolationEnabled") {
            if (!ParsePresetInt(val, iv) || (iv != 0 && iv != 1)) {
                ::MessageBoxA(hDlg, "IsolationEnabled の値が不正です (0 または 1)。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.isolation_enabled = iv;
        } else if (key == "ToolDiameter") {
            if (!ParsePresetDouble(val, dv) || dv <= 0.0) {
                ::MessageBoxA(hDlg, "ToolDiameter は 0 より大きい数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.tool_diameter = dv;
        } else if (key == "IsolationPasses") {
            if (!ParsePresetInt(val, iv) || iv < 1) {
                ::MessageBoxA(hDlg, "IsolationPasses は 1 以上の整数である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.isolation_passes = iv;
        } else if (key == "IsolationOverlap") {
            if (!ParsePresetDouble(val, dv) || dv < 0.0 || dv > 0.8) {
                ::MessageBoxA(hDlg, "IsolationOverlap は 0.0〜0.8 の範囲である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.isolation_overlap = dv;
        } else if (key == "SimplifyTolerance") {
            if (!ParsePresetDouble(val, dv) || dv < 0.0) {
                ::MessageBoxA(hDlg, "SimplifyTolerance は 0 以上である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.simplify_tolerance = dv;
        } else if (key == "DrillAsPoints") {
            if (!ParsePresetInt(val, iv) || (iv != 0 && iv != 1)) {
                ::MessageBoxA(hDlg, "DrillAsPoints の値が不正です (0 または 1)。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.drill_as_points = iv;
        } else if (key == "AutoOrigin") {
            if (!ParsePresetInt(val, iv) || (iv != 0 && iv != 1)) {
                ::MessageBoxA(hDlg, "AutoOrigin の値が不正です (0 または 1)。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.auto_origin = iv;
        } else if (key == "EdgeCutMode") {
            if (!ParsePresetInt(val, iv) || iv < 0 || iv > 3) {
                ::MessageBoxA(hDlg, "EdgeCutMode の値が範囲外です (0〜3)。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.edge_cut_mode = iv;
        } else if (key == "EdgeToolDiameter") {
            if (!ParsePresetDouble(val, dv) || dv <= 0.0) {
                ::MessageBoxA(hDlg, "EdgeToolDiameter は 0 より大きい数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.edge_tool_diameter = dv;
        } else if (key == "EdgeMargin") {
            if (!ParsePresetDouble(val, dv) || dv < 0.0) {
                ::MessageBoxA(hDlg, "EdgeMargin は 0 以上である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.edge_margin = dv;
        } else if (key == "EdgeGapMode") {
            if (!ParsePresetInt(val, iv) || iv < 0 || iv > 3) {
                ::MessageBoxA(hDlg, "EdgeGapMode の値が範囲外です (0〜3)。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.edge_gap_mode = iv;
        } else if (key == "EdgeGapSize") {
            if (!ParsePresetDouble(val, dv) || dv < 0.0) {
                ::MessageBoxA(hDlg, "EdgeGapSize は 0 以上である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.edge_gap_size = dv;
        } else if (key == "MillHoleMinDiameter") {
            if (!ParsePresetDouble(val, dv) || dv < 0.0) {
                ::MessageBoxA(hDlg, "MillHoleMinDiameter は 0 以上である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newOpts.mill_hole_min_diameter = dv;
        } else if (key == "AutoExportNci") {
            if (!ParsePresetInt(val, iv) || (iv != 0 && iv != 1)) {
                ::MessageBoxA(hDlg, "AutoExportNci の値が不正です。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newAutoExport = iv;
        } else if (key == "PrefixNciByBoard") {
            if (!ParsePresetInt(val, iv) || (iv != 0 && iv != 1)) {
                ::MessageBoxA(hDlg, "PrefixNciByBoard の値が不正です。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newPrefix = iv;
        } else if (key == "CutCuSpindle") {
            if (!ParsePresetInt(val, iv) || iv <= 0) {
                ::MessageBoxA(hDlg, "CutCuSpindle は 1 以上の整数である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.copper_spindle = iv;
        } else if (key == "CutCuFeed") {
            if (!ParsePresetDouble(val, dv) || dv <= 0.0) {
                ::MessageBoxA(hDlg, "CutCuFeed は 0 より大きい数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.copper_feed = dv;
        } else if (key == "CutCuZFeed") {
            if (!ParsePresetDouble(val, dv) || dv <= 0.0) {
                ::MessageBoxA(hDlg, "CutCuZFeed は 0 より大きい数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.copper_zfeed = dv;
        } else if (key == "CutCuR") {
            if (!ParsePresetDouble(val, dv) || dv <= 0.0) {
                ::MessageBoxA(hDlg, "CutCuR は 0 より大きい数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.copper_r = dv;
        } else if (key == "CutCuZCut") {
            if (!ParsePresetDouble(val, dv) || dv >= 0.0) {
                ::MessageBoxA(hDlg, "CutCuZCut は 0 未満の数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.copper_zcut = dv;
        } else if (key == "CutEdSpindle") {
            if (!ParsePresetInt(val, iv) || iv <= 0) {
                ::MessageBoxA(hDlg, "CutEdSpindle は 1 以上の整数である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.edge_spindle = iv;
        } else if (key == "CutEdFeed") {
            if (!ParsePresetDouble(val, dv) || dv <= 0.0) {
                ::MessageBoxA(hDlg, "CutEdFeed は 0 より大きい数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.edge_feed = dv;
        } else if (key == "CutEdZFeed") {
            if (!ParsePresetDouble(val, dv) || dv <= 0.0) {
                ::MessageBoxA(hDlg, "CutEdZFeed は 0 より大きい数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.edge_zfeed = dv;
        } else if (key == "CutEdR") {
            if (!ParsePresetDouble(val, dv) || dv <= 0.0) {
                ::MessageBoxA(hDlg, "CutEdR は 0 より大きい数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.edge_r = dv;
        } else if (key == "CutEdDeepFinal") {
            if (!ParsePresetDouble(val, dv) || dv >= 0.0) {
                ::MessageBoxA(hDlg, "CutEdDeepFinal は 0 未満の数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.edge_deep_final = dv;
        } else if (key == "CutEdZStep") {
            if (!ParsePresetDouble(val, dv) || dv >= 0.0) {
                ::MessageBoxA(hDlg, "CutEdZStep は 0 未満の数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.edge_zstep = dv;
        } else if (key == "CutDrSpindle") {
            if (!ParsePresetInt(val, iv) || iv <= 0) {
                ::MessageBoxA(hDlg, "CutDrSpindle は 1 以上の整数である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.drill_spindle = iv;
        } else if (key == "CutDrFeed") {
            if (!ParsePresetDouble(val, dv) || dv <= 0.0) {
                ::MessageBoxA(hDlg, "CutDrFeed は 0 より大きい数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.drill_feed = dv;
        } else if (key == "CutDrR") {
            if (!ParsePresetDouble(val, dv) || dv <= 0.0) {
                ::MessageBoxA(hDlg, "CutDrR は 0 より大きい数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.drill_r = dv;
        } else if (key == "CutDrZ") {
            if (!ParsePresetDouble(val, dv) || dv >= 0.0) {
                ::MessageBoxA(hDlg, "CutDrZ は 0 未満の数値である必要があります。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.drill_z = dv;
        } else if (key == "CutDrCircle") {
            if (!ParsePresetInt(val, iv) || (iv != 0 && iv != 1)) {
                ::MessageBoxA(hDlg, "CutDrCircle の値が不正です (0 または 1)。", "ReadKiCad", MB_OK | MB_ICONSTOP);
                return;
            }
            newCut.drill_circle = iv;
        }
    }

    if (!hasHeader || !hasVersion) {
        ::MessageBoxA(hDlg, "[ReadKiCadPreset] セクションまたは Version=1 が見つかりません。", "ReadKiCad", MB_OK | MB_ICONSTOP);
        return;
    }

    g_options = newOpts;
    g_cuttingParams = newCut;
    g_autoExportNci = newAutoExport;
    g_prefixNciByBoard = newPrefix;
    InitOptionControls(hDlg);
    ::MessageBoxA(hDlg, "プリセットを読み込みました。", "ReadKiCad", MB_OK | MB_ICONINFORMATION);
}

static INT_PTR CALLBACK OptionsDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
    static RkOptions s_backupOptions;
    static RkCuttingParams s_backupCutting;
    static int32_t s_backupAutoExport = 0;
    static int32_t s_backupPrefix = 0;
    UNREFERENCED_PARAMETER(lParam);
    switch (msg) {
    case WM_INITDIALOG:
        s_backupOptions = g_options;
        s_backupCutting = g_cuttingParams;
        s_backupAutoExport = g_autoExportNci;
        s_backupPrefix = g_prefixNciByBoard;
        InitOptionControls(hDlg);
        return TRUE;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDC_CHK_ISOLATION:
            UpdateIsolationControlsState(hDlg);
            return TRUE;

        case IDC_COMBO_EDGE_MODE:
        case IDC_COMBO_EDGE_GAP:
            if (HIWORD(wParam) == CBN_SELCHANGE) {
                UpdateEdgeControlsState(hDlg);
            }
            return TRUE;

        case IDC_BTN_CUTTING_PARAMS:
            ::DialogBoxParamA(g_hModule, MAKEINTRESOURCEA(IDD_CUTTING_PARAMS), hDlg, CuttingDlgProc, 0);
            return TRUE;

        case IDC_BTN_PREVIEW:
            PreviewBatchInputs(hDlg);
            return TRUE;

        case IDC_BTN_PRESET_SAVE:
            SavePresetWithDialog(hDlg);
            return TRUE;

        case IDC_BTN_PRESET_LOAD:
            LoadPresetWithDialog(hDlg);
            return TRUE;

        case IDOK:
            if (!ApplyOptionControls(hDlg)) {
                return TRUE;
            }
            SaveOptionsToRegistry();
            ::EndDialog(hDlg, IDOK);
            return TRUE;

        case IDCANCEL:
            g_options = s_backupOptions;
            g_cuttingParams = s_backupCutting;
            g_autoExportNci = s_backupAutoExport;
            g_prefixNciByBoard = s_backupPrefix;
            ::EndDialog(hDlg, IDCANCEL);
            return TRUE;
        }
        break;
    }
    return FALSE;
}

static BOOL LoadInputsToDocument(NCVCHANDLE hDoc, const std::vector<PendingInput>& inputs)
{
    if (inputs.empty()) {
        return FALSE;
    }

    std::vector<std::string> utf8Paths;
    utf8Paths.reserve(inputs.size());
    for (size_t i = 0; i < inputs.size(); ++i) {
        std::string u8;
        if (!ConvertWideToUtf8(inputs[i].path.c_str(), u8)) {
            ::MessageBoxA(NCVC_GetMainWnd(), "ファイルパスの文字コード変換に失敗しました。", "ReadKiCad", MB_OK | MB_ICONSTOP);
            return FALSE;
        }
        utf8Paths.push_back(u8);
    }

    std::vector<RkInputFile> rkInputs;
    rkInputs.reserve(inputs.size());
    for (size_t i = 0; i < inputs.size(); ++i) {
        RkInputFile item;
        item.path_utf8 = utf8Paths[i].c_str();
        item.kind = inputs[i].kind;
        rkInputs.push_back(item);
    }

    RkDocument doc;
    ::ZeroMemory(&doc, sizeof(doc));
    char errBuf[512] = { 0 };

    if (!rk_load_inputs(rkInputs.data(), rkInputs.size(), &g_options, &doc, errBuf, sizeof(errBuf))) {
        std::wstring errWide;
        const wchar_t* dispErr = L"KiCad ファイルの読み込みに失敗しました。";
        if (errBuf[0] != '\0') {
            if (ConvertUtf8ToWide(errBuf, errWide)) {
                dispErr = errWide.c_str();
            }
        }
        ::MessageBoxW(NCVC_GetMainWnd(), dispErr, L"ReadKiCad", MB_OK | MB_ICONSTOP);
        return FALSE;
    }

    std::wstring warningsWide;
    if (doc.warnings_utf8 != nullptr && doc.warnings_utf8[0] != '\0') {
        ConvertUtf8ToWide(doc.warnings_utf8, warningsWide);
    }

    BOOL bOk = TRUE;
    if (doc.count > 0) {
        NCVC_MainfrmProgressRange(0, static_cast<int>(doc.count));
    }
    for (size_t i = 0; i < doc.count; ++i) {
        if ((i & 0xFF) == 0) {
            NCVC_MainfrmProgressPos(static_cast<int>(i));
        }
        const RkPrimitive& prim = doc.primitives[i];
        DXFDATA dxf;
        ::ZeroMemory(&dxf, sizeof(dxf));
        dxf.dwSize = sizeof(DXFDATA);
        ::lstrcpynA(dxf.szLayer, prim.layer, sizeof(dxf.szLayer));
        dxf.nLayer = DXFCAMLAYER;
        dxf.ptS.x = prim.x1;
        dxf.ptS.y = prim.y1;

        switch (prim.kind) {
        case RK_PRIM_POINT:
            dxf.enType = DXFPOINTDATA;
            break;
        case RK_PRIM_LINE:
            dxf.enType = DXFLINEDATA;
            dxf.de.ptE.x = prim.x2;
            dxf.de.ptE.y = prim.y2;
            break;
        case RK_PRIM_CIRCLE:
            dxf.enType = DXFCIRCLEDATA;
            dxf.de.dR = prim.r;
            break;
        case RK_PRIM_ARC:
            dxf.enType = DXFARCDATA;
            dxf.de.arc.r = prim.r;
            dxf.de.arc.sq = prim.start_deg;
            dxf.de.arc.eq = prim.end_deg;
            break;
        default:
            continue;
        }

        if (!NCVC_AddDXFData(hDoc, &dxf)) {
            bOk = FALSE;
            break;
        }
    }
    NCVC_MainfrmProgressPos(0);

    if (bOk && doc.has_origin) {
        DPOINT ptOrg;
        ptOrg.x = doc.origin_x;
        ptOrg.y = doc.origin_y;
        ptOrg.z = 0.0;
        NCVC_SetDXFCutterOrigin(hDoc, &ptOrg, 1.0, FALSE);
    }

    std::vector<std::string> uniqueLayers;
    if (bOk && g_autoExportNci) {
        for (size_t i = 0; i < doc.count; ++i) {
            std::string layerName(doc.primitives[i].layer);
            bool exists = false;
            for (size_t j = 0; j < uniqueLayers.size(); ++j) {
                if (uniqueLayers[j] == layerName) {
                    exists = true;
                    break;
                }
            }
            if (!exists && !layerName.empty()) {
                uniqueLayers.push_back(layerName);
            }
        }
    }

    rk_free_document(&doc);

    if (bOk && g_autoExportNci && !inputs.empty()) {
        std::wstring outDir = ExtractDirectoryPath(inputs[0].path);
        if (!outDir.empty()) {
            std::wstring prefix;
            std::wstring nclName = L"pcb_layers.ncl";
            if (g_prefixNciByBoard) {
                prefix = ExtractBoardPrefix(inputs[0].path);
                if (!prefix.empty()) {
                    nclName = prefix + L"_layers.ncl";
                }
            }
            ExportNciFilesToFolder(NCVC_GetMainWnd(), outDir, nclName, prefix, uniqueLayers);
        }
    }

    if (!bOk) {
        ::MessageBoxA(NCVC_GetMainWnd(), "NCVC への図形データ登録に失敗しました。", "ReadKiCad", MB_OK | MB_ICONSTOP);
    } else if (!warningsWide.empty()) {
        ::MessageBoxW(NCVC_GetMainWnd(), warningsWide.c_str(), L"ReadKiCad - 警告", MB_OK | MB_ICONWARNING);
    }
    return bOk;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved)
{
    UNREFERENCED_PARAMETER(lpReserved);
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        g_hModule = hModule;
        ::DisableThreadLibraryCalls(hModule);
    }
    return TRUE;
}

// NCVC アドイン初期化関数
NCADDIN BOOL NCVC_Initialize(LPNCVCINITIALIZE nci)
{
    static const char szReadMenuName[] = "KiCadデータを開く...";
    static const char szReadFuncName[] = "ReadKiCad_Menu";
    static const int nReadMenuIdx[] = {
        NCVCADIN_ARY_APPFILE, NCVCADIN_ARY_NCDFILE, NCVCADIN_ARY_DXFFILE
    };

    static const char szOptMenuName[] = "ReadKiCadオプション設定...";
    static const char szOptFuncName[] = "ReadKiCad_Opt";
    static const int nOptMenuIdx[] = {
        NCVCADIN_ARY_APPOPTION, NCVCADIN_ARY_NCDOPTION, NCVCADIN_ARY_DXFOPTION
    };

    if (!nci) {
        return FALSE;
    }

    LoadOptionsFromRegistry();

    nci->dwSize = sizeof(NCVCINITIALIZE);
    nci->dwType =
        NCVCADIN_FLG_APPFILE | NCVCADIN_FLG_NCDFILE | NCVCADIN_FLG_DXFFILE |
        NCVCADIN_FLG_APPOPTION | NCVCADIN_FLG_NCDOPTION | NCVCADIN_FLG_DXFOPTION;
    nci->nToolBar = -1;

    for (size_t i = 0; i < SIZEOF(nReadMenuIdx); ++i) {
        nci->lpszMenuName[nReadMenuIdx[i]] = szReadMenuName;
        nci->lpszFuncName[nReadMenuIdx[i]] = szReadFuncName;
    }
    for (size_t i = 0; i < SIZEOF(nOptMenuIdx); ++i) {
        nci->lpszMenuName[nOptMenuIdx[i]] = szOptMenuName;
        nci->lpszFuncName[nOptMenuIdx[i]] = szOptFuncName;
    }

    nci->lpszAddinName = g_szModuleName;
    nci->lpszCopyright = "Copyright (c) 2026 Altairu";
    nci->lpszSupport = "https://github.com/Altairu/ReadKiCad";
    nci->lpszComment = "KiCad ガーバー / ドリル一括読み込みアドイン（ミラー・アイソレーション・外形タブ・.nci出力対応）";

    for (size_t i = 0; i < SIZEOF(g_szFileExt); ++i) {
        NCVC_AddDXFExtensionFunc(g_szFileExt[i], g_szModuleName, g_szSerialFunc);
    }

    return TRUE;
}

// メニュー選択時の一括インポートダイアログ
NCADDIN void ReadKiCad_Menu(void)
{
    INT_PTR res = ::DialogBoxParamA(
        g_hModule,
        MAKEINTRESOURCEA(IDD_IMPORT),
        NCVC_GetMainWnd(),
        ImportDlgProc,
        0
    );
    if (res != IDOK || g_pendingBatchInputs.empty()) {
        g_pendingBatchInputs.clear();
        return;
    }

    std::string primaryFile;
    if (!ConvertWideToAcp(g_pendingBatchInputs[0].path.c_str(), primaryFile)) {
        primaryFile = "ReadKiCad";
    }
    NCVC_CreateDXFDocument(primaryFile.c_str(), g_szBatchFunc);
    g_pendingBatchInputs.clear();
}

// オプションメニュー選択時の設定ダイアログ
NCADDIN void ReadKiCad_Opt(void)
{
    ::DialogBoxParamA(
        g_hModule,
        MAKEINTRESOURCEA(IDD_OPTIONS),
        NCVC_GetMainWnd(),
        OptionsDlgProc,
        0
    );
}

// D&D や通常ファイル開く時に呼ばれる単一ファイル読み込み
NCADDIN BOOL ReadKiCad(NCVCHANDLE hDoc, LPCTSTR pszFile)
{
    if (!pszFile) {
        return FALSE;
    }
    std::wstring widePath;
    if (!ConvertAcpToWide(pszFile, widePath)) {
        return FALSE;
    }
    std::vector<PendingInput> inputs;
    inputs.push_back(PendingInput{ widePath, RK_FILE_AUTO });
    return LoadInputsToDocument(hDoc, inputs);
}

// 一括インポート時に呼ばれる複数ファイル統合読み込み
NCADDIN BOOL ReadKiCad_Batch(NCVCHANDLE hDoc, LPCTSTR pszFile)
{
    std::vector<PendingInput> inputs = g_pendingBatchInputs;
    g_pendingBatchInputs.clear();
    if (inputs.empty() && pszFile) {
        std::wstring widePath;
        if (!ConvertAcpToWide(pszFile, widePath)) {
            return FALSE;
        }
        inputs.push_back(PendingInput{ widePath, RK_FILE_AUTO });
    }
    return LoadInputsToDocument(hDoc, inputs);
}
