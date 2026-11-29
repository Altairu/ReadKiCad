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

static const size_t RK_PATH_BUF_LEN = 4096;

struct PendingInput {
    std::string path;
    int32_t kind;
};

static HMODULE g_hModule = NULL;
static RkOptions g_options;
static RkCuttingParams g_cuttingParams;
static int32_t g_autoExportNci = 0;
static int32_t g_prefixNciByBoard = 0;
static std::vector<PendingInput> g_pendingBatchInputs;
static char g_lastDir[RK_PATH_BUF_LEN] = { 0 };

// 文字列を UTF-8 から CP_ACP (Shift-JIS) へ変換する
static BOOL ConvertUtf8ToAcp(const char* src, std::string& outAcp)
{
    if (!src) {
        return FALSE;
    }
    int wideLen = ::MultiByteToWideChar(CP_UTF8, 0, src, -1, NULL, 0);
    if (wideLen <= 0) {
        outAcp.assign(src);
        return FALSE;
    }
    std::vector<wchar_t> wideBuf(static_cast<size_t>(wideLen));
    if (::MultiByteToWideChar(CP_UTF8, 0, src, -1, wideBuf.data(), wideLen) <= 0) {
        outAcp.assign(src);
        return FALSE;
    }
    int acpLen = ::WideCharToMultiByte(CP_ACP, 0, wideBuf.data(), -1, NULL, 0, NULL, NULL);
    if (acpLen <= 0) {
        outAcp.assign(src);
        return FALSE;
    }
    std::vector<char> acpBuf(static_cast<size_t>(acpLen));
    if (::WideCharToMultiByte(CP_ACP, 0, wideBuf.data(), -1, acpBuf.data(), acpLen, NULL, NULL) <= 0) {
        outAcp.assign(src);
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

static std::string ExtractDirectoryPath(const std::string& fullPath)
{
    size_t pos = fullPath.find_last_of("\\/");
    if (pos == std::string::npos) {
        return std::string();
    }
    if (pos == 2 && fullPath.size() >= 3 && fullPath[1] == ':') {
        return fullPath.substr(0, 3);
    }
    if (pos == 0) {
        return fullPath.substr(0, 1);
    }
    return fullPath.substr(0, pos);
}

static std::string ToLowerAscii(const std::string& s)
{
    std::string out = s;
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(out[i])));
    }
    return out;
}

static std::string ExtractBoardPrefix(const std::string& fullPath)
{
    size_t slash = fullPath.find_last_of("\\/");
    std::string fileName = (slash == std::string::npos) ? fullPath : fullPath.substr(slash + 1);
    size_t dot = fileName.find_last_of('.');
    std::string stem = (dot == std::string::npos) ? fileName : fileName.substr(0, dot);

    static const char* kSuffixes[] = {
        "-edge_cuts", "_edge_cuts", "-edge.cuts", "_edge.cuts",
        "-b_cu", "_b_cu", "-b.cu", "_b.cu",
        "-f_cu", "_f_cu", "-f.cu", "_f.cu",
        "-cubottom", "_cubottom", "-cutop", "_cutop",
        "-npth", "_npth", "-pth", "_pth",
        "-drl", "_drl", "-outline", "_outline", "-boardoutline", "_boardoutline", "-profile", "_profile"
    };
    std::string lowerStem = ToLowerAscii(stem);
    for (size_t i = 0; i < SIZEOF(kSuffixes); ++i) {
        std::string suf(kSuffixes[i]);
        if (lowerStem.size() > suf.size() &&
            lowerStem.compare(lowerStem.size() - suf.size(), suf.size(), suf) == 0) {
            stem.erase(stem.size() - suf.size());
            break;
        }
    }
    return stem;
}
// 文字列を CP_ACP から UTF-8 へ変換する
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
    g_options.edge_gap_size = edgeGapSize;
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
    const char* dirAcp,
    const char* nclNameAcp,
    const char* filePrefixAcp,
    const std::vector<std::string>& layers
)
{
    std::string dirUtf8;
    std::string nclUtf8;
    std::string prefixUtf8;
    if (!ConvertAcpToUtf8(dirAcp, dirUtf8) ||
        !ConvertAcpToUtf8(nclNameAcp ? nclNameAcp : "", nclUtf8) ||
        !ConvertAcpToUtf8(filePrefixAcp ? filePrefixAcp : "", prefixUtf8)) {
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
        std::string errAcp;
        const char* dispErr = ".nci / .ncl ファイルの書き出しに失敗しました。";
        if (errBuf[0] != '\0') {
            ConvertUtf8ToAcp(errBuf, errAcp);
            dispErr = errAcp.c_str();
        }
        ::MessageBoxA(hOwner, dispErr, "ReadKiCad", MB_OK | MB_ICONSTOP);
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

            char szOut[RK_PATH_BUF_LEN] = "pcb_layers.ncl";
            OPENFILENAMEA ofn;
            ::ZeroMemory(&ofn, sizeof(ofn));
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hDlg;
            ofn.lpstrFilter = "NCVC Layer File (*.ncl)\0*.ncl\0All Files (*.*)\0*.*\0\0";
            ofn.lpstrFile = szOut;
            ofn.nMaxFile = sizeof(szOut);
            ofn.lpstrInitialDir = (g_lastDir[0] != '\0') ? g_lastDir : NULL;
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
            ofn.lpstrDefExt = "ncl";

            if (::GetSaveFileNameA(&ofn)) {
                std::string fullOut(szOut);
                std::string dirPath = ExtractDirectoryPath(fullOut);
                size_t slashPos = fullOut.find_last_of("\\/");
                std::string fileName = (slashPos == std::string::npos) ? fullOut : fullOut.substr(slashPos + 1);
                if (!dirPath.empty()) {
                    ::lstrcpynA(g_lastDir, dirPath.c_str(), sizeof(g_lastDir));
                }
                std::vector<std::string> emptyLayers;
                if (ExportNciFilesToFolder(hDlg, dirPath.c_str(), fileName.c_str(), "", emptyLayers)) {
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

static void AutoFillCompanionFiles(HWND hDlg, const std::string& selectedPath)
{
    std::string dir = ExtractDirectoryPath(selectedPath);
    if (dir.empty()) {
        return;
    }
    std::string prefix = ExtractBoardPrefix(selectedPath);
    std::string lowerPrefix = ToLowerAscii(prefix);

    std::string searchPattern = dir;
    if (searchPattern.back() != '\\' && searchPattern.back() != '/') {
        searchPattern.push_back('\\');
    }
    std::string dirWithSlash = searchPattern;
    searchPattern += "*.*";

    char curCopper[RK_PATH_BUF_LEN] = { 0 };
    char curEdge[RK_PATH_BUF_LEN] = { 0 };
    char curPth[RK_PATH_BUF_LEN] = { 0 };
    char curNpth[RK_PATH_BUF_LEN] = { 0 };
    ::GetDlgItemTextA(hDlg, IDC_EDIT_COPPER, curCopper, sizeof(curCopper));
    ::GetDlgItemTextA(hDlg, IDC_EDIT_EDGE, curEdge, sizeof(curEdge));
    ::GetDlgItemTextA(hDlg, IDC_EDIT_DRILL, curPth, sizeof(curPth));
    ::GetDlgItemTextA(hDlg, IDC_EDIT_DRILL_NPTH, curNpth, sizeof(curNpth));

    std::string bestCopper;
    std::string bestEdge;
    std::string bestPth;
    std::string bestNpth;
    int bestCopperScore = -1;

    WIN32_FIND_DATAA fd;
    HANDLE hFind = ::FindFirstFileA(searchPattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        return;
    }

    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        std::string name(fd.cFileName);
        std::string lower = ToLowerAscii(name);
        if (!lowerPrefix.empty() && lower.compare(0, lowerPrefix.size(), lowerPrefix) != 0) {
            continue;
        }

        size_t dot = lower.find_last_of('.');
        std::string ext = (dot == std::string::npos) ? "" : lower.substr(dot + 1);
        std::string full = dirWithSlash + name;

        if (ext == "drl" || ext == "xln" || ext == "exc") {
            if (lower.find("npth") != std::string::npos) {
                if (bestNpth.empty()) {
                    bestNpth = full;
                }
            } else {
                if (bestPth.empty()) {
                    bestPth = full;
                }
            }
        } else if (ext == "gbr" || ext == "gbl" || ext == "gtl" || ext == "gm1" || ext == "gko") {
            bool isEdge =
                (lower.find("edge_cuts") != std::string::npos ||
                 lower.find("edge.cuts") != std::string::npos ||
                 lower.find("outline") != std::string::npos ||
                 lower.find("boardoutline") != std::string::npos ||
                 lower.find("profile") != std::string::npos ||
                 ext == "gm1" || ext == "gko");
            if (isEdge) {
                if (bestEdge.empty()) {
                    bestEdge = full;
                }
            } else {
                int score = -1;
                if (lower.find("b_cu") != std::string::npos || lower.find("b.cu") != std::string::npos ||
                    lower.find("cubottom") != std::string::npos || ext == "gbl") {
                    score = 3;
                } else if (lower.find("f_cu") != std::string::npos || lower.find("f.cu") != std::string::npos ||
                           lower.find("cutop") != std::string::npos || ext == "gtl") {
                    score = 2;
                }
                if (score > bestCopperScore) {
                    bestCopperScore = score;
                    bestCopper = full;
                }
            }
        }
    } while (::FindNextFileA(hFind, &fd));

    ::FindClose(hFind);

    if (curCopper[0] == '\0' && !bestCopper.empty()) {
        ::SetDlgItemTextA(hDlg, IDC_EDIT_COPPER, bestCopper.c_str());
    }
    if (curEdge[0] == '\0' && !bestEdge.empty()) {
        ::SetDlgItemTextA(hDlg, IDC_EDIT_EDGE, bestEdge.c_str());
    }
    if (curPth[0] == '\0' && !bestPth.empty()) {
        ::SetDlgItemTextA(hDlg, IDC_EDIT_DRILL, bestPth.c_str());
    }
    if (curNpth[0] == '\0' && !bestNpth.empty()) {
        ::SetDlgItemTextA(hDlg, IDC_EDIT_DRILL_NPTH, bestNpth.c_str());
    }
}

static void BrowseFileToEdit(HWND hDlg, int editId, const char* filter, const char* defExt)
{
    char szFile[RK_PATH_BUF_LEN] = { 0 };
    ::GetDlgItemTextA(hDlg, editId, szFile, sizeof(szFile));

    OPENFILENAMEA ofn;
    ::ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hDlg;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = szFile;
    ofn.nMaxFile = sizeof(szFile);
    ofn.lpstrInitialDir = (szFile[0] == '\0' && g_lastDir[0] != '\0') ? g_lastDir : NULL;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    ofn.lpstrDefExt = defExt;

    if (::GetOpenFileNameA(&ofn)) {
        ::SetDlgItemTextA(hDlg, editId, szFile);
        std::string dir = ExtractDirectoryPath(szFile);
        if (!dir.empty()) {
            ::lstrcpynA(g_lastDir, dir.c_str(), sizeof(g_lastDir));
        }
        AutoFillCompanionFiles(hDlg, szFile);
    }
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
                "Gerber Files (*.gbr;*.gbl;*.gtl)\0*.gbr;*.gbl;*.gtl\0All Files (*.*)\0*.*\0\0",
                "gbr"
            );
            return TRUE;

        case IDC_BTN_BROWSE_EDGE:
            BrowseFileToEdit(
                hDlg,
                IDC_EDIT_EDGE,
                "Edge Cuts Gerber (*.gbr;*.gm1;*.gko)\0*.gbr;*.gm1;*.gko\0All Files (*.*)\0*.*\0\0",
                "gbr"
            );
            return TRUE;

        case IDC_BTN_BROWSE_DRILL:
            BrowseFileToEdit(
                hDlg,
                IDC_EDIT_DRILL,
                "Excellon Drill (*.drl;*.xln;*.exc)\0*.drl;*.xln;*.exc\0All Files (*.*)\0*.*\0\0",
                "drl"
            );
            return TRUE;

        case IDC_BTN_BROWSE_DRILL_NPTH:
            BrowseFileToEdit(
                hDlg,
                IDC_EDIT_DRILL_NPTH,
                "Excellon Drill (*.drl;*.xln;*.exc)\0*.drl;*.xln;*.exc\0All Files (*.*)\0*.*\0\0",
                "drl"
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

        case IDOK: {
            char copper[RK_PATH_BUF_LEN] = { 0 };
            char edge[RK_PATH_BUF_LEN] = { 0 };
            char drillPth[RK_PATH_BUF_LEN] = { 0 };
            char drillNpth[RK_PATH_BUF_LEN] = { 0 };
            ::GetDlgItemTextA(hDlg, IDC_EDIT_COPPER, copper, sizeof(copper));
            ::GetDlgItemTextA(hDlg, IDC_EDIT_EDGE, edge, sizeof(edge));
            ::GetDlgItemTextA(hDlg, IDC_EDIT_DRILL, drillPth, sizeof(drillPth));
            ::GetDlgItemTextA(hDlg, IDC_EDIT_DRILL_NPTH, drillNpth, sizeof(drillNpth));

            if (copper[0] == '\0' && edge[0] == '\0' && drillPth[0] == '\0' && drillNpth[0] == '\0') {
                ::MessageBoxA(hDlg, "少なくとも1つのファイルを選択してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
                return TRUE;
            }
            if (!ApplyOptionControls(hDlg)) {
                return TRUE;
            }
            SaveOptionsToRegistry();

            g_pendingBatchInputs.clear();
            if (copper[0] != '\0') {
                g_pendingBatchInputs.push_back(PendingInput{ copper, RK_FILE_COPPER });
            }
            if (drillPth[0] != '\0') {
                g_pendingBatchInputs.push_back(PendingInput{ drillPth, RK_FILE_DRILL });
            }
            if (drillNpth[0] != '\0') {
                g_pendingBatchInputs.push_back(PendingInput{ drillNpth, RK_FILE_DRILL });
            }
            if (edge[0] != '\0') {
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

static INT_PTR CALLBACK OptionsDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam)
{
    UNREFERENCED_PARAMETER(lParam);
    switch (msg) {
    case WM_INITDIALOG:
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

        case IDOK:
            if (!ApplyOptionControls(hDlg)) {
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

static BOOL LoadInputsToDocument(NCVCHANDLE hDoc, const std::vector<PendingInput>& inputs)
{
    if (inputs.empty()) {
        return FALSE;
    }

    std::vector<std::string> utf8Paths;
    utf8Paths.reserve(inputs.size());
    for (size_t i = 0; i < inputs.size(); ++i) {
        std::string u8;
        if (!ConvertAcpToUtf8(inputs[i].path.c_str(), u8)) {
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
        std::string errAcp;
        const char* dispErr = "KiCad ファイルの読み込みに失敗しました。";
        if (errBuf[0] != '\0') {
            ConvertUtf8ToAcp(errBuf, errAcp);
            dispErr = errAcp.c_str();
        }
        ::MessageBoxA(NCVC_GetMainWnd(), dispErr, "ReadKiCad", MB_OK | MB_ICONSTOP);
        return FALSE;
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
        std::string outDir = ExtractDirectoryPath(inputs[0].path);
        if (!outDir.empty()) {
            std::string prefix;
            std::string nclName = "pcb_layers.ncl";
            if (g_prefixNciByBoard) {
                prefix = ExtractBoardPrefix(inputs[0].path);
                if (!prefix.empty()) {
                    nclName = prefix + "_layers.ncl";
                }
            }
            ExportNciFilesToFolder(NCVC_GetMainWnd(), outDir.c_str(), nclName.c_str(), prefix.c_str(), uniqueLayers);
        }
    }

    if (!bOk) {
        ::MessageBoxA(NCVC_GetMainWnd(), "NCVC への図形データ登録に失敗しました。", "ReadKiCad", MB_OK | MB_ICONSTOP);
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

    std::string primaryFile = g_pendingBatchInputs[0].path;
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
    std::vector<PendingInput> inputs;
    inputs.push_back(PendingInput{ pszFile, RK_FILE_AUTO });
    return LoadInputsToDocument(hDoc, inputs);
}

// 一括インポート時に呼ばれる複数ファイル統合読み込み
NCADDIN BOOL ReadKiCad_Batch(NCVCHANDLE hDoc, LPCTSTR pszFile)
{
    std::vector<PendingInput> inputs = g_pendingBatchInputs;
    g_pendingBatchInputs.clear();
    if (inputs.empty() && pszFile) {
        inputs.push_back(PendingInput{ pszFile, RK_FILE_AUTO });
    }
    return LoadInputsToDocument(hDoc, inputs);
}
