// ReadKiCad.cpp : NCVC 用 KiCad 読み込みアドイン DLL

#include <windows.h>
#include <commdlg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
    "gbr", "drl", "gbl", "gtl", "gm1", "gko"
};
static const char* g_szModuleName = "ReadKiCad";
static const char* g_szSerialFunc = "ReadKiCad";
static const char* g_szBatchFunc = "ReadKiCad_Batch";

static HMODULE g_hModule = NULL;
static RkOptions g_options;
static RkCuttingParams g_cuttingParams;
static int32_t g_autoExportNci = 0;
static std::vector<std::string> g_pendingBatchFiles;
static char g_lastDir[MAX_PATH] = { 0 };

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
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.6g", val);
    ::RegSetValueExA(hKey, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(buf), static_cast<DWORD>(strlen(buf) + 1));
}

static void LoadOptionsFromRegistry(void)
{
    g_options = rk_default_options();
    g_cuttingParams = rk_default_cutting_params();
    g_autoExportNci = 0;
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
    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.4g", g_options.tool_diameter);
    ::SetDlgItemTextA(hDlg, IDC_EDIT_TOOL_DIA, buf);

    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%d", g_options.isolation_passes);
    ::SetDlgItemTextA(hDlg, IDC_EDIT_PASSES, buf);

    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.4g", g_options.isolation_overlap);
    ::SetDlgItemTextA(hDlg, IDC_EDIT_OVERLAP, buf);

    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.4g", g_options.simplify_tolerance);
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

    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.4g", g_options.edge_tool_diameter);
    ::SetDlgItemTextA(hDlg, IDC_EDIT_EDGE_TOOL_DIA, buf);

    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.4g", g_options.edge_margin);
    ::SetDlgItemTextA(hDlg, IDC_EDIT_EDGE_MARGIN, buf);

    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.4g", g_options.edge_gap_size);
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
    if (endPtr == buf) {
        return FALSE;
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

    double toolDia = g_options.tool_diameter;
    double overlap = g_options.isolation_overlap;
    double simplify = g_options.simplify_tolerance;

    if (!ReadDoubleEdit(hDlg, IDC_EDIT_TOOL_DIA, toolDia) || toolDia <= 0.0) {
        ::MessageBoxA(hDlg, "ツール径には 0 より大きい数値を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    BOOL okInt = FALSE;
    int passes = static_cast<int>(::GetDlgItemInt(hDlg, IDC_EDIT_PASSES, &okInt, TRUE));
    if (!okInt || passes < 1) {
        ::MessageBoxA(hDlg, "周回数には 1 以上の整数を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    if (!ReadDoubleEdit(hDlg, IDC_EDIT_OVERLAP, overlap) || overlap < 0.0 || overlap > 0.8) {
        ::MessageBoxA(hDlg, "オーバーラップは 0.0 から 0.8 の範囲で入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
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
    if (!ReadDoubleEdit(hDlg, IDC_EDIT_EDGE_TOOL_DIA, edgeToolDia) || edgeToolDia <= 0.0) {
        ::MessageBoxA(hDlg, "外形ツール径には 0 より大きい数値を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    if (!ReadDoubleEdit(hDlg, IDC_EDIT_EDGE_MARGIN, edgeMargin) || edgeMargin < 0.0) {
        ::MessageBoxA(hDlg, "外形マージンには 0 以上の数値を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    if (!ReadDoubleEdit(hDlg, IDC_EDIT_EDGE_GAP_SIZE, edgeGapSize) || edgeGapSize < 0.0) {
        ::MessageBoxA(hDlg, "保持タブ幅には 0 以上の数値を入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }

    g_options.mirror_axis = sel;
    g_options.isolation_enabled = (::IsDlgButtonChecked(hDlg, IDC_CHK_ISOLATION) == BST_CHECKED) ? 1 : 0;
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
        _snprintf_s(buf, sizeof(buf), _TRUNCATE, "%.4g", v);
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
        !ReadDoubleEdit(hDlg, IDC_EDIT_CU_ZCUT, p.copper_zcut) || p.copper_zcut > 0.0) {
        ::MessageBoxA(hDlg, "銅箔の送り速度は正の値、切り込み Z は 0 以下で入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    if (!ReadDoubleEdit(hDlg, IDC_EDIT_ED_FEED, p.edge_feed) || p.edge_feed <= 0.0 ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_ED_ZFEED, p.edge_zfeed) || p.edge_zfeed <= 0.0 ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_ED_R, p.edge_r) ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_ED_DEEP, p.edge_deep_final) || p.edge_deep_final > 0.0 ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_ED_ZSTEP, p.edge_zstep) || p.edge_zstep >= 0.0) {
        ::MessageBoxA(hDlg, "外形の送り速度は正の値、最終 Z とステップ Z は負の値で入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }
    if (!ReadDoubleEdit(hDlg, IDC_EDIT_DR_FEED, p.drill_feed) || p.drill_feed <= 0.0 ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_DR_R, p.drill_r) ||
        !ReadDoubleEdit(hDlg, IDC_EDIT_DR_Z, p.drill_z) || p.drill_z > 0.0) {
        ::MessageBoxA(hDlg, "ドリルの Z 送りは正の値、穴深さ Z は 0 以下で入力してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
        return FALSE;
    }

    p.drill_circle = (::IsDlgButtonChecked(hDlg, IDC_CHK_DR_CIRCLE) == BST_CHECKED) ? 1 : 0;
    g_cuttingParams = p;
    return TRUE;
}

static BOOL ExportNciFilesToFolder(
    HWND hOwner,
    const char* dirAcp,
    const char* nclNameAcp,
    const std::vector<std::string>& layers
)
{
    std::string dirUtf8;
    std::string nclUtf8;
    if (!ConvertAcpToUtf8(dirAcp, dirUtf8) || !ConvertAcpToUtf8(nclNameAcp, nclUtf8)) {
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
    if (!rk_export_nci_files(
            dirUtf8.c_str(),
            nclUtf8.c_str(),
            layerPtrs.empty() ? NULL : layerPtrs.data(),
            layerPtrs.size(),
            &g_cuttingParams,
            errBuf,
            sizeof(errBuf))) {
        ::MessageBoxA(
            hOwner,
            errBuf[0] ? errBuf : ".nci / .ncl ファイルの書き出しに失敗しました。",
            "ReadKiCad",
            MB_OK | MB_ICONSTOP
        );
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
            return TRUE;

        case IDC_BTN_EXPORT_NCI: {
            if (!ApplyCuttingControls(hDlg)) {
                return TRUE;
            }
            SaveOptionsToRegistry();

            char szOut[MAX_PATH] = "pcb_layers.ncl";
            OPENFILENAMEA ofn;
            ::ZeroMemory(&ofn, sizeof(ofn));
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hDlg;
            ofn.lpstrFilter = "NCVC Layer File (*.ncl)\0*.ncl\0All Files (*.*)\0*.*\0\0";
            ofn.lpstrFile = szOut;
            ofn.nMaxFile = MAX_PATH;
            ofn.lpstrInitialDir = (g_lastDir[0] != '\0') ? g_lastDir : NULL;
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
            ofn.lpstrDefExt = "ncl";

            if (::GetSaveFileNameA(&ofn)) {
                char dirPath[MAX_PATH] = { 0 };
                ::lstrcpynA(dirPath, szOut, sizeof(dirPath));
                char* slash = strrchr(dirPath, '\\');
                const char* fileName = "pcb_layers.ncl";
                if (slash) {
                    *slash = '\0';
                    fileName = slash + 1;
                }
                std::vector<std::string> emptyLayers;
                if (ExportNciFilesToFolder(hDlg, dirPath, fileName, emptyLayers)) {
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

static void BrowseFileToEdit(HWND hDlg, int editId, const char* filter, const char* defExt)
{
    char szFile[MAX_PATH] = { 0 };
    ::GetDlgItemTextA(hDlg, editId, szFile, MAX_PATH);

    OPENFILENAMEA ofn;
    ::ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hDlg;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = szFile;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = (szFile[0] == '\0' && g_lastDir[0] != '\0') ? g_lastDir : NULL;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    ofn.lpstrDefExt = defExt;

    if (::GetOpenFileNameA(&ofn)) {
        ::SetDlgItemTextA(hDlg, editId, szFile);
        ::lstrcpynA(g_lastDir, szFile, sizeof(g_lastDir));
        char* lastSlash = strrchr(g_lastDir, '\\');
        if (lastSlash) {
            *lastSlash = '\0';
        }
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
            char copper[MAX_PATH] = { 0 };
            char edge[MAX_PATH] = { 0 };
            char drill[MAX_PATH] = { 0 };
            ::GetDlgItemTextA(hDlg, IDC_EDIT_COPPER, copper, MAX_PATH);
            ::GetDlgItemTextA(hDlg, IDC_EDIT_EDGE, edge, MAX_PATH);
            ::GetDlgItemTextA(hDlg, IDC_EDIT_DRILL, drill, MAX_PATH);

            if (copper[0] == '\0' && edge[0] == '\0' && drill[0] == '\0') {
                ::MessageBoxA(hDlg, "少なくとも1つのファイルを選択してください。", "ReadKiCad", MB_OK | MB_ICONWARNING);
                return TRUE;
            }
            if (!ApplyOptionControls(hDlg)) {
                return TRUE;
            }
            SaveOptionsToRegistry();

            g_pendingBatchFiles.clear();
            if (edge[0] != '\0') {
                g_pendingBatchFiles.push_back(edge);
            }
            if (copper[0] != '\0') {
                g_pendingBatchFiles.push_back(copper);
            }
            if (drill[0] != '\0') {
                g_pendingBatchFiles.push_back(drill);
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

static BOOL LoadPathsToDocument(NCVCHANDLE hDoc, const std::vector<std::string>& acpPaths)
{
    if (acpPaths.empty()) {
        return FALSE;
    }

    std::vector<std::string> utf8Paths;
    utf8Paths.reserve(acpPaths.size());
    for (size_t i = 0; i < acpPaths.size(); ++i) {
        std::string u8;
        if (!ConvertAcpToUtf8(acpPaths[i].c_str(), u8)) {
            ::MessageBoxA(NCVC_GetMainWnd(), "ファイルパスの文字コード変換に失敗しました。", "ReadKiCad", MB_OK | MB_ICONSTOP);
            return FALSE;
        }
        utf8Paths.push_back(u8);
    }

    std::vector<const char*> ptrs;
    ptrs.reserve(utf8Paths.size());
    for (size_t i = 0; i < utf8Paths.size(); ++i) {
        ptrs.push_back(utf8Paths[i].c_str());
    }

    RkDocument doc;
    ::ZeroMemory(&doc, sizeof(doc));
    char errBuf[512] = { 0 };

    if (!rk_load_files(ptrs.data(), ptrs.size(), &g_options, &doc, errBuf, sizeof(errBuf))) {
        ::MessageBoxA(
            NCVC_GetMainWnd(),
            errBuf[0] ? errBuf : "KiCad ファイルの読み込みに失敗しました。",
            "ReadKiCad",
            MB_OK | MB_ICONSTOP
        );
        return FALSE;
    }

    BOOL bOk = TRUE;
    for (size_t i = 0; i < doc.count; ++i) {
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

    if (bOk && g_autoExportNci && !acpPaths.empty()) {
        char outDir[MAX_PATH] = { 0 };
        ::lstrcpynA(outDir, acpPaths[0].c_str(), sizeof(outDir));
        char* slash = strrchr(outDir, '\\');
        if (slash) {
            *slash = '\0';
            ExportNciFilesToFolder(NCVC_GetMainWnd(), outDir, "pcb_layers.ncl", uniqueLayers);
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
    if (res != IDOK || g_pendingBatchFiles.empty()) {
        g_pendingBatchFiles.clear();
        return;
    }

    std::string primaryFile = g_pendingBatchFiles[0];
    NCVC_CreateDXFDocument(primaryFile.c_str(), g_szBatchFunc);
    g_pendingBatchFiles.clear();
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
    std::vector<std::string> files;
    files.push_back(pszFile);
    return LoadPathsToDocument(hDoc, files);
}

// 一括インポート時に呼ばれる複数ファイル統合読み込み
NCADDIN BOOL ReadKiCad_Batch(NCVCHANDLE hDoc, LPCTSTR pszFile)
{
    std::vector<std::string> files = g_pendingBatchFiles;
    g_pendingBatchFiles.clear();
    if (files.empty() && pszFile) {
        files.push_back(pszFile);
    }
    return LoadPathsToDocument(hDoc, files);
}
