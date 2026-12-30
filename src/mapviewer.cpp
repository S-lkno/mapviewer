#define UNICODE
#define _UNICODE
#define NOMINMAX
#define _WIN32_WINNT 0x0601

#include <windows.h>
#include <windowsx.h>
#include <gdiplus.h>
#include <shlobj.h>
#include <commdlg.h>
#include <shellapi.h>
#include <commctrl.h>
#include <string>
#include <vector>
#include <deque>
#include <unordered_map>
#include <map>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <cwctype>
#include <cstdint>
#include <cstdlib>

using namespace std;
using namespace Gdiplus;

static const int STATUS_H = 26;
static const int TOOLBAR_H = 42;
static const double PI = 3.14159265358979323846;

struct TbItem {
    int id;
    int x, w;
    wstring label;
};

// ================= 数据结构 =================
struct TileLevel {
    unordered_map<uint64_t, wstring> tiles; // key=(x<<32)|origY
    int minX = INT_MAX, maxX = INT_MIN;
    int origMinY = INT_MAX, origMaxY = INT_MIN;
    int count = 0;
};

enum TileState { TILE_LOADING = 0, TILE_READY = 1, TILE_FAILED = 2 };

struct CacheKey {
    int layer, z, x, y, sub; // sub: 0=道路/卫星底图, 1=混合图道路叠加层
    bool operator==(const CacheKey& o) const {
        return layer == o.layer && z == o.z && x == o.x && y == o.y && sub == o.sub;
    }
};

struct CacheKeyHash {
    size_t operator()(const CacheKey& k) const {
        uint64_t h = (uint64_t)(uint32_t)k.layer * 0x9E3779B97F4A7C15ull;
        h ^= (uint64_t)(uint32_t)k.z * 0xBF58476D1CE4E5B9ull + (h << 6) + (h >> 2);
        h ^= (uint64_t)(uint32_t)k.x * 0x94D049BB133111EBull + (h << 6) + (h >> 2);
        h ^= (uint64_t)(uint32_t)k.y + (h << 6) + (h >> 2);
        h ^= (uint64_t)(uint32_t)k.sub + (h << 6) + (h >> 2);
        return (size_t)h;
    }
};

struct CacheItem {
    Bitmap* bmp = nullptr;
    uint32_t last = 0;
    TileState state = TILE_LOADING;
    size_t bytes = 0;
};

struct DecodeTask {
    CacheKey key;
    wstring path;
    uint64_t gen;
};

struct MapLayer {
    int id = 0;
    wstring name, root;
    int type = 0; // 0=道路图, 1=混合图(卫星底图 + 道路叠加层)
    bool visible = true;
    double opacity = 1.0;
    map<int, TileLevel> levels;        // 道路图瓦片 / 混合图卫星底图
    map<int, TileLevel> overlayLevels; // 混合图道路叠加层（透明 PNG）
};

struct ViewBookmark {
    wstring name;
    int z;
    double camX, camY, scale;
};

struct PtFeature {
    double lon, lat;
    wstring name, desc, source;
    bool manual;
    uint32_t color;
};

struct LineFeature {
    vector<pair<double,double>> coords;
    wstring name, desc, source;
    uint32_t color;
};

struct PolyFeature {
    vector<vector<pair<double,double>>> rings;
    wstring name, desc, source;
    uint32_t color;
};

struct BoundaryLayer {
    wstring name;   // 文件名去掉扩展名，如 XXX.kml -> XXX
    wstring path;
    bool visible = true;
    vector<LineFeature> lines;
};

struct InputDlgData {
    wstring name, desc;
    wstring title;
    bool ok = false;
};

struct FeatureSnapshot {
    vector<PtFeature> points;
    vector<LineFeature> lines;
    vector<PolyFeature> polys;
    int colorIdx;
};

// ================= 全局 =================
HINSTANCE g_hInst;
HWND g_hwnd;
int g_clientW = 1200, g_clientH = 800;
Bitmap* g_backBuffer = nullptr;
int g_backBufferW = 0, g_backBufferH = 0;

vector<MapLayer> g_layers;
int g_nextLayerId = 1;
unordered_map<CacheKey, CacheItem, CacheKeyHash> g_cache;
uint64_t g_cacheBytes = 0;
uint64_t g_cacheGen = 1;
CRITICAL_SECTION g_cacheCS;
CRITICAL_SECTION g_taskCS;
CONDITION_VARIABLE g_taskCV;
deque<DecodeTask> g_tasks;
bool g_workersStop = false;
vector<HANDLE> g_workerThreads;
volatile LONG g_readyFlag = 0;
static const uint64_t CACHE_BUDGET_BYTES = 128ull * 1024 * 1024;
static const size_t CACHE_MAX_ENTRIES = 1500;
int g_ctxPointIdx = -1;
int g_ctxX = 0, g_ctxY = 0;

bool g_measureMode = false;
bool g_areaMode = false;
bool g_lastMeasureArea = false;
bool g_gcjFix = true;            // WGS84 -> GCJ-02 坐标纠偏（高德/MapABC 瓦片）
bool g_showBoundaries = true;    // 新加载边界线的默认可见状态
bool g_parseToBoundary = false;  // 导入时标记为边界线
vector<BoundaryLayer> g_boundaries;
BoundaryLayer* g_currentBoundaryTarget = nullptr;
HMENU g_hBoundaryMenu = nullptr;
bool AnyBoundaryVisible();
bool g_stitchSelectMode = false;
bool g_stitchDragging = false;
bool g_stitchSelValid = false;
int g_stitchX0 = 0, g_stitchY0 = 0, g_stitchX1 = 0, g_stitchY1 = 0;
int g_stitchSelZ = 0;
double g_stitchWx0 = 0, g_stitchWy0 = 0, g_stitchWx1 = 0, g_stitchWy1 = 0;
int g_measureUnit = 0; // 0 公制自动, 1 公里, 2 海里
int g_dragNodeIdx = -1;
vector<pair<double,double>> g_measurePts;
vector<FeatureSnapshot> g_undoStack, g_redoStack;
vector<ViewBookmark> g_bookmarks;
HMENU g_hBookmarkMenu = nullptr;
bool g_fullscreen = false;
bool g_mouseTracking = false;
RECT g_savedWinRect = {};
LONG_PTR g_savedWinStyle = 0;
double g_mouseLon = 0, g_mouseLat = 0;
bool g_mouseInMap = false;
HWND g_hwndSaveBtn = nullptr;
HWND g_hwndAddLayerBtn = nullptr;
HWND g_hwndLayersBtn = nullptr;
HWND g_hwndMeasureBtn = nullptr;
HWND g_hwndSlider = nullptr;
HFONT g_ctrlFont = nullptr;
HFONT g_boldFont = nullptr;
bool g_sliderGuard = false;
vector<int> g_sliderLevels;
vector<TbItem> g_tbItems;
int g_tbHover = 0;
int g_tbPressed = 0;
bool g_tbSliderDrag = false;
static const int TB_SLIDER_X = 12;
static const int TB_SLIDER_W = 150;
static const int TB_SLIDER_PAD = 7;
wstring g_statusText; // 临时提示（扫描/错误信息）
vector<PtFeature> g_points;
vector<LineFeature> g_lines;
vector<PolyFeature> g_polys;

int g_curZ = -1;
double g_camX = 0, g_camY = 0, g_scale = 256;

bool g_tms = false;
bool g_grid = false;
bool g_showLabels = true;
bool g_alwaysLabels = true;
bool g_showLines = true;
bool g_autoSwitch = true;
bool g_addMode = false;
bool g_darkBg = true;

uint32_t g_frameSeq = 0;
bool g_needRender = true;
bool g_needOverlay = true;

bool g_dragging = false;
int g_downX = 0, g_downY = 0, g_lastX = 0, g_lastY = 0;
int g_movedDist = 0;

const uint32_t PALETTE[] = {
    0xFFFF9800, 0xFF00E5FF, 0xFFFF4081, 0xFF76FF03,
    0xFFFFD600, 0xFFE040FB, 0xFF18FFFF, 0xFFFF6E40
};
int g_colorIdx = 0;

// 菜单 ID
enum {
    ID_FILE_OPEN_TILES = 1001,
    ID_FILE_IMPORT_VEC = 1002,
    ID_FILE_EXPORT_KML = 1003,
    ID_FILE_EXPORT_GPX = 1004,
    ID_FILE_EXPORT_PNG = 1005,
    ID_FILE_EXIT = 1006,
    ID_FILE_SAVE = 1007,
    ID_BTN_SAVE = 1008,
    ID_VIEW_FIT = 1101,
    ID_VIEW_ZOOMIN = 1102,
    ID_VIEW_ZOOMOUT = 1103,
    ID_VIEW_AUTOSWITCH = 1104,
    ID_VIEW_TMS = 1105,
    ID_VIEW_GRID = 1106,
    ID_VIEW_LABELS = 1107,
    ID_VIEW_BG = 1108,
    ID_VIEW_BOUNDARY = 1109,
    ID_VIEW_GCJFIX = 1110,
    ID_LABEL_ADD = 1201,
    ID_LABEL_CLEAR = 1202,
    ID_CTX_ADD_LABEL = 1301,
    ID_CTX_EDIT_LABEL = 1302,
    ID_CTX_DELETE_LABEL = 1303,
    ID_TOOL_MEASURE = 1401,
    ID_TOOL_MEASURE_CLEAR = 1402,
    ID_BTN_ADD_LAYER = 1010,
    ID_BTN_LAYERS = 1011,
    ID_BTN_MEASURE = 1012,
    ID_SLIDER_Z = 1013,
    ID_BTN_BOUNDARY = 1014,
    ID_BTN_GCJFIX = 1015,
    ID_FILE_IMPORT_BOUNDARY = 1016,
    ID_BTN_MORE = 1017,
    ID_LAYER_TOGGLE_BASE = 2000,
    ID_LAYER_DELETE_BASE = 2100,
    ID_LAYER_CLEAR_ALL = 2200,
    ID_LAYER_UP_BASE = 2300,
    ID_LAYER_DOWN_BASE = 2400,
    ID_LAYER_OPACITY_BASE = 2500,
    ID_BOUNDARY_TOGGLE_BASE = 2700,
    ID_BOUNDARY_SHOW_ALL = 2800,
    ID_BOUNDARY_HIDE_ALL = 2801,
    ID_BOUNDARY_CLEAR_ALL = 2802,
    ID_FILE_STITCH = 1009,
    ID_EDIT_UNDO = 1501,
    ID_EDIT_REDO = 1502,
    ID_TOOL_AREA = 1403,
    ID_TOOL_MEASURE_COPY = 1404,
    ID_TOOL_UNIT_METRIC = 1410,
    ID_TOOL_UNIT_KM = 1411,
    ID_TOOL_UNIT_NMI = 1412,
    ID_VIEW_LANDMARKS = 1603,
    ID_VIEW_FULLSCREEN = 1604,
    ID_VIEW_BOOKMARK_ADD = 1605,
    ID_BOOKMARK_FIRST = 1610,
    ID_BOOKMARK_LAST = 1659,
    ID_BOOKMARK_CLEAR = 1660,
    ID_HELP_KEYS = 1701,
    ID_HELP_ABOUT = 1702,
    WM_APP_TILE_READY = WM_APP + 1,
    WM_APP_AUTOLOAD = WM_APP + 2
};

// ================= 工具函数 =================
uint64_t MakeCacheKey(int z, int x, int y) {
    return ((uint64_t)z << 56) | ((uint64_t)x << 28) | (uint64_t)y;
}

bool IsNumberDir(const wstring& s) {
    if (s.empty() || s.size() > 9) return false;
    for (wchar_t c : s) if (c < L'0' || c > L'9') return false;
    return true;
}

wstring GetExtLower(const wstring& path) {
    size_t dot = path.rfind(L'.');
    if (dot == wstring::npos) return L"";
    wstring e = path.substr(dot);
    for (auto& c : e) c = (wchar_t)towlower(c);
    return e;
}

wstring GetExeDir() {
    wchar_t buf[MAX_PATH];
    GetModuleFileNameW(NULL, buf, MAX_PATH);
    wstring p = buf;
    size_t pos = p.find_last_of(L"\\/");
    return pos == wstring::npos ? L"." : p.substr(0, pos);
}

void LonLatToWorld(double lon, double lat, int z, double& wx, double& wy) {
    double n = ldexp(1.0, z);
    wx = (lon + 180.0) / 360.0 * n;
    double la = max(-85.05112878, min(85.05112878, lat)) * PI / 180.0;
    wy = (1.0 - log(tan(la) + 1.0 / cos(la)) / PI) / 2.0 * n;
}

void WorldToLonLat(int z, double wx, double wy, double& lon, double& lat) {
    double n = ldexp(1.0, z);
    lon = wx / n * 360.0 - 180.0;
    lat = atan(sinh(PI * (1.0 - 2.0 * wy / n))) * 180.0 / PI;
}

// ================= WGS84 / GCJ-02 坐标纠偏 =================
bool OutOfChina(double lon, double lat) {
    return lon < 72.004 || lon > 137.8347 || lat < 0.8293 || lat > 55.8271;
}

double GcjTransformLat(double x, double y) {
    double ret = -100.0 + 2.0 * x + 3.0 * y + 0.2 * y * y + 0.1 * x * y + 0.2 * sqrt(fabs(x));
    ret += (20.0 * sin(6.0 * x * PI) + 20.0 * sin(2.0 * x * PI)) * 2.0 / 3.0;
    ret += (20.0 * sin(y * PI) + 40.0 * sin(y / 3.0 * PI)) * 2.0 / 3.0;
    ret += (160.0 * sin(y / 12.0 * PI) + 320.0 * sin(y * PI / 30.0)) * 2.0 / 3.0;
    return ret;
}

double GcjTransformLon(double x, double y) {
    double ret = 300.0 + x + 2.0 * y + 0.1 * x * x + 0.1 * x * y + 0.1 * sqrt(fabs(x));
    ret += (20.0 * sin(6.0 * x * PI) + 20.0 * sin(2.0 * x * PI)) * 2.0 / 3.0;
    ret += (20.0 * sin(x * PI) + 40.0 * sin(x / 3.0 * PI)) * 2.0 / 3.0;
    ret += (150.0 * sin(x / 12.0 * PI) + 300.0 * sin(x / 30.0 * PI)) * 2.0 / 3.0;
    return ret;
}

void Wgs84ToGcj02(double lon, double lat, double& glon, double& glat) {
    if (OutOfChina(lon, lat)) { glon = lon; glat = lat; return; }
    const double a = 6378245.0;
    const double ee = 0.00669342162296594323;
    double dLat = GcjTransformLat(lon - 105.0, lat - 35.0);
    double dLon = GcjTransformLon(lon - 105.0, lat - 35.0);
    double radLat = lat / 180.0 * PI;
    double magic = sin(radLat);
    magic = 1.0 - ee * magic * magic;
    double sqrtMagic = sqrt(magic);
    dLat = (dLat * 180.0) / ((a * (1.0 - ee)) / (magic * sqrtMagic) * PI);
    dLon = (dLon * 180.0) / (a / sqrtMagic * cos(radLat) * PI);
    glon = lon + dLon;
    glat = lat + dLat;
}

void Gcj02ToWgs84(double glon, double glat, double& lon, double& lat) {
    if (OutOfChina(glon, glat)) { lon = glon; lat = glat; return; }
    double wlon = glon, wlat = glat;
    for (int i = 0; i < 5; i++) {
        double tlon, tlat;
        Wgs84ToGcj02(wlon, wlat, tlon, tlat);
        wlon += glon - tlon;
        wlat += glat - tlat;
    }
    lon = wlon;
    lat = wlat;
}

inline void ToDisplayLonLat(double lon, double lat, double& outLon, double& outLat) {
    if (g_gcjFix) Wgs84ToGcj02(lon, lat, outLon, outLat);
    else { outLon = lon; outLat = lat; }
}

inline void FromDisplayLonLat(double lon, double lat, double& outLon, double& outLat) {
    if (g_gcjFix) Gcj02ToWgs84(lon, lat, outLon, outLat);
    else { outLon = lon; outLat = lat; }
}

double HaversineDist(double lon1, double lat1, double lon2, double lat2) {
    const double R = 6371000.0;
    double p1 = lat1 * PI / 180.0, p2 = lat2 * PI / 180.0;
    double dp = (lat2 - lat1) * PI / 180.0;
    double dl = (lon2 - lon1) * PI / 180.0;
    double a = sin(dp / 2) * sin(dp / 2) + cos(p1) * cos(p2) * sin(dl / 2) * sin(dl / 2);
    double c = 2 * atan2(sqrt(a), sqrt(max(0.0, 1.0 - a)));
    return R * c;
}

wstring FormatDist(double meters) {
    wchar_t buf[64];
    if (g_measureUnit == 2) {
        swprintf(buf, 64, L"%.3f 海里", meters / 1852.0);
    } else if (g_measureUnit == 1) {
        swprintf(buf, 64, L"%.3f km", meters / 1000.0);
    } else if (meters < 1000.0) {
        swprintf(buf, 64, L"%.1f m", meters);
    } else {
        swprintf(buf, 64, L"%.2f km", meters / 1000.0);
    }
    return buf;
}

wstring FormatArea(double m2) {
    wchar_t buf[64];
    if (m2 >= 1000000.0) swprintf(buf, 64, L"%.3f km²", m2 / 1000000.0);
    else swprintf(buf, 64, L"%.1f m²", m2);
    return buf;
}

double MeasureTotal() {
    double total = 0;
    for (size_t i = 1; i < g_measurePts.size(); i++) {
        total += HaversineDist(g_measurePts[i - 1].first, g_measurePts[i - 1].second,
            g_measurePts[i].first, g_measurePts[i].second);
    }
    return total;
}

double MeasureArea() {
    size_t n = g_measurePts.size();
    if (n < 3) return 0;
    double sum = 0;
    for (size_t i = 0; i < n; i++) {
        auto& a = g_measurePts[i];
        auto& b = g_measurePts[(i + 1) % n];
        double lon1 = a.first * PI / 180.0, lat1 = a.second * PI / 180.0;
        double lon2 = b.first * PI / 180.0, lat2 = b.second * PI / 180.0;
        sum += (lon2 - lon1) * (2.0 + sin(lat1) + sin(lat2));
    }
    const double R = 6371000.0;
    return fabs(sum) * R * R / 2.0;
}

void PushUndo() {
    FeatureSnapshot s;
    s.points = g_points;
    s.lines = g_lines;
    s.polys = g_polys;
    s.colorIdx = g_colorIdx;
    g_undoStack.push_back(std::move(s));
    if (g_undoStack.size() > 50) g_undoStack.erase(g_undoStack.begin());
    g_redoStack.clear();
}

void RestoreFeatures(const FeatureSnapshot& s) {
    g_points = s.points;
    g_lines = s.lines;
    g_polys = s.polys;
    g_colorIdx = s.colorIdx;
    g_needRender = true;
    if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
}

void DoUndo() {
    if (g_undoStack.empty()) return;
    FeatureSnapshot cur;
    cur.points = g_points; cur.lines = g_lines; cur.polys = g_polys; cur.colorIdx = g_colorIdx;
    g_redoStack.push_back(std::move(cur));
    FeatureSnapshot s = std::move(g_undoStack.back());
    g_undoStack.pop_back();
    RestoreFeatures(s);
}

void DoRedo() {
    if (g_redoStack.empty()) return;
    FeatureSnapshot cur;
    cur.points = g_points; cur.lines = g_lines; cur.polys = g_polys; cur.colorIdx = g_colorIdx;
    g_undoStack.push_back(std::move(cur));
    FeatureSnapshot s = std::move(g_redoStack.back());
    g_redoStack.pop_back();
    RestoreFeatures(s);
}

bool CopyTextToClipboard(const wstring& text) {
    if (!g_hwnd || !OpenClipboard(g_hwnd)) return false;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (h) {
        void* p = GlobalLock(h);
        if (p) {
            memcpy(p, text.c_str(), bytes);
            GlobalUnlock(h);
            SetClipboardData(CF_UNICODETEXT, h);
        } else {
            GlobalFree(h);
        }
    }
    CloseClipboard();
    return true;
}

wstring BuildMeasureText() {
    wstring out;
    wchar_t buf[256];
    if (g_lastMeasureArea) {
        wstring area = FormatArea(MeasureArea());
        swprintf(buf, 256, L"面积测量  %s  (%d 点)", area.c_str(), (int)g_measurePts.size());
        out = buf;
        out += L"\r\n";
    } else {
        wstring total = FormatDist(MeasureTotal());
        swprintf(buf, 256, L"测距总长  %s  (%d 点 / %d 段)", total.c_str(),
            (int)g_measurePts.size(), g_measurePts.size() >= 2 ? (int)g_measurePts.size() - 1 : 0);
        out = buf;
        out += L"\r\n";
    }
    for (size_t i = 1; i < g_measurePts.size(); i++) {
        double d = HaversineDist(g_measurePts[i - 1].first, g_measurePts[i - 1].second,
            g_measurePts[i].first, g_measurePts[i].second);
        wstring ds = FormatDist(d);
        swprintf(buf, 256, L"第 %d 段: %s\r\n", (int)i, ds.c_str());
        out += buf;
    }
    return out;
}

void AddPoint(double lon, double lat, const wstring& name, const wstring& desc, const wstring& source, bool manual) {
    if (g_parseToBoundary) return;
    if (!isfinite(lon) || !isfinite(lat)) return;
    PtFeature p;
    p.lon = lon; p.lat = lat;
    p.name = name.empty() ? L"未命名" : name;
    p.desc = desc;
    p.source = source;
    p.manual = manual;
    p.color = PALETTE[g_colorIdx++ % 8];
    g_points.push_back(p);
}

void AddLine(const vector<pair<double,double>>& coords, const wstring& name, const wstring& desc, const wstring& source) {
    vector<pair<double,double>> clean;
    for (auto& c : coords) if (isfinite(c.first) && isfinite(c.second)) clean.push_back(c);
    if (clean.size() < 2) return;
    LineFeature l;
    l.coords = clean;
    l.name = name; l.desc = desc; l.source = source;
    if (g_parseToBoundary) {
        l.color = 0xFFFF5252;
        if (g_currentBoundaryTarget) g_currentBoundaryTarget->lines.push_back(l);
    } else {
        l.color = PALETTE[g_colorIdx++ % 8];
        g_lines.push_back(l);
    }
}

void AddPoly(const vector<vector<pair<double,double>>>& rings, const wstring& name, const wstring& desc, const wstring& source) {
    if (g_parseToBoundary) {
        for (auto& ring : rings) {
            vector<pair<double,double>> closed = ring;
            if (closed.size() >= 2) closed.push_back(closed.front());
            AddLine(closed, name, desc, source);
        }
        return;
    }
    vector<vector<pair<double,double>>> clean;
    for (auto& r : rings) {
        vector<pair<double,double>> rr;
        for (auto& c : r) if (isfinite(c.first) && isfinite(c.second)) rr.push_back(c);
        if (rr.size() >= 3) clean.push_back(rr);
    }
    if (clean.empty()) return;
    PolyFeature p;
    p.rings = clean;
    p.name = name; p.desc = desc; p.source = source;
    p.color = PALETTE[g_colorIdx++ % 8];
    g_polys.push_back(p);
}

// ================= 文件读写 =================
vector<BYTE> ReadAllBytes(const wstring& path) {
    vector<BYTE> out;
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return out;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz > 0) {
        out.resize(sz);
        fread(out.data(), 1, sz, f);
    }
    fclose(f);
    return out;
}

wstring BytesToWString(const vector<BYTE>& bytes) {
    if (bytes.size() >= 2) {
        if (bytes[0] == 0xFF && bytes[1] == 0xFE) {
            size_t n = (bytes.size() - 2) / 2;
            wstring s(n, 0);
            memcpy(&s[0], bytes.data() + 2, n * 2);
            return s;
        }
        if (bytes[0] == 0xFE && bytes[1] == 0xFF) {
            size_t n = (bytes.size() - 2) / 2;
            wstring s(n, 0);
            for (size_t i = 0; i < n; i++)
                s[i] = (wchar_t)((bytes[2 + i * 2] << 8) | bytes[3 + i * 2]);
            return s;
        }
    }
    size_t off = 0;
    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) off = 3;
    const char* ptr = (const char*)bytes.data() + off;
    int len = (int)(bytes.size() - off);
    if (len <= 0) return L"";
    int wlen = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ptr, len, NULL, 0);
    if (wlen > 0) {
        wstring s(wlen, 0);
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ptr, len, &s[0], wlen);
        return s;
    }
    wlen = MultiByteToWideChar(CP_ACP, 0, ptr, len, NULL, 0);
    if (wlen <= 0) return L"";
    wstring s(wlen, 0);
    MultiByteToWideChar(CP_ACP, 0, ptr, len, &s[0], wlen);
    return s;
}

bool SaveTextFileUtf8(const wstring& path, const wstring& text) {
    int len = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), NULL, 0, NULL, NULL);
    string s(len, 0);
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &s[0], len, NULL, NULL);
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    BYTE bom[3] = {0xEF, 0xBB, 0xBF};
    fwrite(bom, 1, 3, f);
    fwrite(s.data(), 1, s.size(), f);
    fclose(f);
    return true;
}

// ================= XML 简单解析 =================
wstring XmlEscape(const wstring& s) {
    wstring out;
    for (wchar_t c : s) {
        if (c == L'&') out += L"&amp;";
        else if (c == L'<') out += L"&lt;";
        else if (c == L'>') out += L"&gt;";
        else if (c == L'"') out += L"&quot;";
        else out += c;
    }
    return out;
}

wstring XmlUnescape(const wstring& s) {
    wstring out;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == L'&') {
            if (s.compare(i, 5, L"&amp;") == 0) { out += L'&'; i += 4; }
            else if (s.compare(i, 4, L"&lt;") == 0) { out += L'<'; i += 3; }
            else if (s.compare(i, 4, L"&gt;") == 0) { out += L'>'; i += 3; }
            else if (s.compare(i, 6, L"&quot;") == 0) { out += L'"'; i += 5; }
            else if (s.compare(i, 6, L"&apos;") == 0) { out += L'\''; i += 5; }
            else out += s[i];
        } else out += s[i];
    }
    return out;
}

wstring GetTagContent(const wstring& block, const wstring& tag) {
    wstring open = L"<" + tag;
    size_t p = block.find(open);
    if (p == wstring::npos) return L"";
    size_t after = p + open.size();
    if (after < block.size() && block[after] != L'>' && block[after] != L' ' && block[after] != L'\t' && block[after] != L'\r' && block[after] != L'\n' && block[after] != L'/')
        return L"";
    size_t gt = block.find(L'>', p);
    if (gt == wstring::npos) return L"";
    if (gt > 0 && block[gt - 1] == L'/') return L"";
    wstring close = L"</" + tag + L">";
    size_t e = block.find(close, gt + 1);
    if (e == wstring::npos) return L"";
    return block.substr(gt + 1, e - gt - 1);
}

wstring GetAttr(const wstring& tagText, const wstring& attr) {
    wstring key = attr + L"=\"";
    size_t p = tagText.find(key);
    if (p == wstring::npos) return L"";
    p += key.size();
    size_t e = tagText.find(L'"', p);
    if (e == wstring::npos) return L"";
    return tagText.substr(p, e - p);
}

vector<pair<double,double>> ParseCoordsText(const wstring& s) {
    vector<pair<double,double>> out;
    size_t i = 0, n = s.size();
    while (i < n) {
        while (i < n && iswspace(s[i])) i++;
        if (i >= n) break;
        size_t j = i;
        while (j < n && !iswspace(s[j])) j++;
        wstring token = s.substr(i, j - i);
        double lon = 0, lat = 0;
        if (swscanf(token.c_str(), L"%lf,%lf", &lon, &lat) == 2)
            out.push_back({lon, lat});
        i = j;
    }
    return out;
}

// ================= 瓦片扫描 / 图层 =================
void ScanDir(const wstring& dir, vector<wstring>& stack, map<int, TileLevel>& levels) {
    wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        wstring full = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
            stack.push_back(fd.cFileName);
            ScanDir(full, stack, levels);
            stack.pop_back();
        } else {
            wstring ext = GetExtLower(fd.cFileName);
            if (ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".bmp") {
                int z = -1, x = -1, y = -1;
                // 情况1：最后三级目录是 z/x/y
                if (stack.size() >= 3) {
                    wstring sz = stack[stack.size() - 3];
                    wstring sx = stack[stack.size() - 2];
                    wstring sy = stack[stack.size() - 1];
                    if (IsNumberDir(sz) && IsNumberDir(sx) && IsNumberDir(sy)) {
                        z = _wtoi(sz.c_str());
                        x = _wtoi(sx.c_str());
                        y = _wtoi(sy.c_str());
                    }
                }
                // 情况2：最后两级目录 z/x，文件名主体是 y
                if (z < 0 && stack.size() >= 2) {
                    wstring sz = stack[stack.size() - 2];
                    wstring sx = stack[stack.size() - 1];
                    if (IsNumberDir(sz) && IsNumberDir(sx)) {
                        wstring base = fd.cFileName;
                        size_t dot = base.rfind(L'.');
                        if (dot != wstring::npos) base = base.substr(0, dot);
                        size_t at = base.find(L'@');
                        if (at != wstring::npos) base = base.substr(0, at);
                        if (IsNumberDir(base)) {
                            z = _wtoi(sz.c_str());
                            x = _wtoi(sx.c_str());
                            y = _wtoi(base.c_str());
                        }
                    }
                }
                if (z >= 0 && z <= 28 && x >= 0 && y >= 0) {
                    TileLevel& L = levels[z];
                    uint64_t tk = ((uint64_t)x << 32) | (uint32_t)y;
                    if (L.tiles.find(tk) == L.tiles.end()) {
                        L.tiles[tk] = full;
                        L.count++;
                        if (x < L.minX) L.minX = x;
                        if (x > L.maxX) L.maxX = x;
                        if (y < L.origMinY) L.origMinY = y;
                        if (y > L.origMaxY) L.origMaxY = y;
                    }
                }
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

wstring BaseNameOf(const wstring& path) {
    wstring p = path;
    while (p.size() > 1 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    size_t pos = p.find_last_of(L"\\/");
    return pos == wstring::npos ? p : p.substr(pos + 1);
}

void ClearCache() {
    EnterCriticalSection(&g_cacheCS);
    g_cacheGen++;
    for (auto& kv : g_cache) delete kv.second.bmp;
    g_cache.clear();
    g_cacheBytes = 0;
    LeaveCriticalSection(&g_cacheCS);
    EnterCriticalSection(&g_taskCS);
    g_tasks.clear();
    LeaveCriticalSection(&g_taskCS);
}

// ================= 多线程瓦片解码 =================
void EnqueueDecode(const CacheKey& key, const wstring& path, uint64_t gen) {
    DecodeTask t;
    t.key = key; t.path = path; t.gen = gen;
    EnterCriticalSection(&g_taskCS);
    g_tasks.push_back(t);
    WakeConditionVariable(&g_taskCV);
    LeaveCriticalSection(&g_taskCS);
}

DWORD WINAPI WorkerProc(LPVOID) {
    for (;;) {
        DecodeTask task;
        EnterCriticalSection(&g_taskCS);
        while (g_tasks.empty() && !g_workersStop)
            SleepConditionVariableCS(&g_taskCV, &g_taskCS, INFINITE);
        if (g_workersStop && g_tasks.empty()) {
            LeaveCriticalSection(&g_taskCS);
            return 0;
        }
        task = g_tasks.front();
        g_tasks.pop_front();
        LeaveCriticalSection(&g_taskCS);

        EnterCriticalSection(&g_cacheCS);
        bool skip = (task.gen != g_cacheGen);
        if (!skip) {
            auto it0 = g_cache.find(task.key);
            if (it0 == g_cache.end() || it0->second.state != TILE_LOADING) skip = true;
        }
        LeaveCriticalSection(&g_cacheCS);
        if (skip) continue;

        Bitmap* bmp = new Bitmap(task.path.c_str());
        bool ok = (bmp->GetLastStatus() == Ok && bmp->GetWidth() > 0 && bmp->GetHeight() > 0);
        if (!ok) { delete bmp; bmp = nullptr; }

        bool notify = false;
        EnterCriticalSection(&g_cacheCS);
        if (task.gen == g_cacheGen) {
            auto it = g_cache.find(task.key);
            if (it != g_cache.end() && it->second.state == TILE_LOADING) {
                if (ok) {
                    it->second.bmp = bmp;
                    it->second.bytes = (size_t)bmp->GetWidth() * (size_t)bmp->GetHeight() * 4;
                    it->second.state = TILE_READY;
                    g_cacheBytes += it->second.bytes;
                } else {
                    it->second.state = TILE_FAILED;
                }
                notify = true;
            } else if (bmp) {
                delete bmp;
            }
        } else if (bmp) {
            delete bmp;
        }
        LeaveCriticalSection(&g_cacheCS);

        if (notify && InterlockedExchange(&g_readyFlag, 1) == 0 && g_hwnd) {
            PostMessageW(g_hwnd, WM_APP_TILE_READY, 0, 0);
        }
    }
}

void StartWorkers() {
    InitializeCriticalSection(&g_cacheCS);
    InitializeCriticalSection(&g_taskCS);
    InitializeConditionVariable(&g_taskCV);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    int n = (int)si.dwNumberOfProcessors;
    if (n < 2) n = 2;
    if (n > 4) n = 4;
    g_workersStop = false;
    for (int i = 0; i < n; i++) {
        HANDLE h = CreateThread(NULL, 0, WorkerProc, NULL, 0, NULL);
        if (h) g_workerThreads.push_back(h);
    }
}

void StopWorkers() {
    EnterCriticalSection(&g_taskCS);
    g_workersStop = true;
    WakeAllConditionVariable(&g_taskCV);
    LeaveCriticalSection(&g_taskCS);
    if (!g_workerThreads.empty()) {
        WaitForMultipleObjects((DWORD)g_workerThreads.size(), g_workerThreads.data(), TRUE, INFINITE);
        for (auto h : g_workerThreads) CloseHandle(h);
        g_workerThreads.clear();
    }
}

// ================= 图层管理 =================
bool DirExistsW(const wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool HasNumericSubdir(const wstring& dir) {
    wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && IsNumberDir(fd.cFileName)) {
            found = true;
            break;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return found;
}

wstring LayerTypeName(const MapLayer& lay) {
    return lay.type == 1 ? L"混合图" : L"道路图";
}

vector<int> AvailableLevels() {
    vector<int> zs;
    for (auto& lay : g_layers) {
        if (!lay.visible) continue;
        for (auto& kv : lay.levels) zs.push_back(kv.first);
        for (auto& kv : lay.overlayLevels) zs.push_back(kv.first);
    }
    sort(zs.begin(), zs.end());
    zs.erase(unique(zs.begin(), zs.end()), zs.end());
    return zs;
}

int TileCountAtLevel(int z) {
    int total = 0;
    for (auto& lay : g_layers) {
        if (!lay.visible) continue;
        auto it = lay.levels.find(z);
        if (it != lay.levels.end()) total += it->second.count;
        auto oit = lay.overlayLevels.find(z);
        if (oit != lay.overlayLevels.end()) total += oit->second.count;
    }
    return total;
}

int TotalTileCount() {
    int total = 0;
    for (auto& lay : g_layers) {
        if (!lay.visible) continue;
        for (auto& kv : lay.levels) total += kv.second.count;
        for (auto& kv : lay.overlayLevels) total += kv.second.count;
    }
    return total;
}

bool GetLevelBounds(int z, int& minX, int& maxX, int& minY, int& maxY) {
    bool any = false;
    int64_t n = (int64_t)1 << z;
    for (auto& lay : g_layers) {
        if (!lay.visible) continue;
        for (int sub = 0; sub < 2; sub++) {
            auto& mp = sub == 0 ? lay.levels : lay.overlayLevels;
            auto it = mp.find(z);
            if (it == mp.end()) continue;
            TileLevel& L = it->second;
            int lminY, lmaxY;
            if (g_tms) {
                lminY = (int)(n - 1 - L.origMaxY);
                lmaxY = (int)(n - 1 - L.origMinY);
            } else {
                lminY = L.origMinY;
                lmaxY = L.origMaxY;
            }
            if (!any) {
                minX = L.minX; maxX = L.maxX; minY = lminY; maxY = lmaxY;
                any = true;
            } else {
                minX = min(minX, L.minX); maxX = max(maxX, L.maxX);
                minY = min(minY, lminY); maxY = max(maxY, lmaxY);
            }
        }
    }
    return any;
}

bool ScanLayerRoot(const wstring& root, MapLayer& lay) {
    lay = MapLayer();
    lay.name = BaseNameOf(root);
    if (lay.name.empty()) lay.name = L"图层";
    lay.root = root;
    wstring satDir = root + L"\\satellite";
    wstring ovDir = root + L"\\overlay";
    if (DirExistsW(satDir) && DirExistsW(ovDir)) {
        // 混合图：卫星底图 + 透明道路/标注叠加层
        vector<wstring> stack;
        ScanDir(satDir, stack, lay.levels);
        stack.clear();
        ScanDir(ovDir, stack, lay.overlayLevels);
        if (lay.levels.empty() && lay.overlayLevels.empty()) return false;
        lay.type = 1;
        return true;
    }
    if (!HasNumericSubdir(root)) return false;
    vector<wstring> stack;
    ScanDir(root, stack, lay.levels);
    if (lay.levels.empty()) return false;
    lay.type = 0;
    return true;
}

void PushLayer(MapLayer&& lay) {
    lay.id = g_nextLayerId++;
    for (auto& old : g_layers) {
        if (old.name == lay.name) {
            lay.name += L" (" + to_wstring(lay.id) + L")";
            break;
        }
    }
    g_layers.push_back(std::move(lay));
}

void FindTileLayersInRoot(const wstring& root, int depth, vector<MapLayer>& out) {
    MapLayer lay;
    if (ScanLayerRoot(root, lay)) {
        out.push_back(std::move(lay));
        return;
    }
    if (depth <= 0) return;
    wstring pattern = root + L"\\*";
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    vector<wstring> subdirs;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        subdirs.push_back(root + L"\\" + fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    sort(subdirs.begin(), subdirs.end());
    for (auto& sub : subdirs) FindTileLayersInRoot(sub, depth - 1, out);
}

bool AddTileLayer(const wstring& root, bool* addedFirst = nullptr) {
    vector<MapLayer> found;
    FindTileLayersInRoot(root, 2, found);
    if (found.empty()) return false;
    bool first = g_layers.empty();
    for (auto& lay : found) PushLayer(std::move(lay));
    if (addedFirst) *addedFirst = first;
    return true;
}

wstring CurrentMapTypeSummary() {
    bool road = false, hyb = false;
    for (auto& lay : g_layers) {
        if (!lay.visible) continue;
        if (lay.type == 1) hyb = true; else road = true;
    }
    if (road && hyb) return L"道路+混合";
    if (hyb) return L"混合图";
    if (road) return L"道路图";
    return L"未加载";
}

void RefreshZoomSlider();
void ResetView();

void DeleteLayer(int idx) {
    if (idx < 0 || idx >= (int)g_layers.size()) return;
    g_layers.erase(g_layers.begin() + idx);
    ClearCache(); // 缓存键带图层 id，简单起见整体清空
    vector<int> zs = AvailableLevels();
    if (zs.empty()) {
        g_curZ = -1;
    } else if (std::find(zs.begin(), zs.end(), g_curZ) == zs.end()) {
        g_curZ = zs.front();
        ResetView();
    }
    RefreshZoomSlider();
    g_needRender = true;
    InvalidateRect(g_hwnd, NULL, FALSE);
}

void RefreshZoomSlider() {
    g_sliderLevels = AvailableLevels();
    if (g_hwnd) {
        g_needOverlay = true;
        RECT r = {0, 0, g_clientW, TOOLBAR_H};
        InvalidateRect(g_hwnd, &r, FALSE);
    }
}

// ================= 视图 =================
void FitToVectors() {
    vector<pair<double,double>> all;
    for (auto& p : g_points) all.push_back({p.lon, p.lat});
    for (auto& l : g_lines) for (auto& c : l.coords) all.push_back(c);
    for (auto& p : g_polys) for (auto& r : p.rings) for (auto& c : r) all.push_back(c);
    if (all.empty()) return;
    double minLon = 1e9, maxLon = -1e9, minLat = 1e9, maxLat = -1e9;
    for (auto& c : all) {
        if (!isfinite(c.first) || !isfinite(c.second)) continue;
        minLon = min(minLon, c.first); maxLon = max(maxLon, c.first);
        minLat = min(minLat, c.second); maxLat = max(maxLat, c.second);
    }
    if (!isfinite(minLon)) return;
    if (g_curZ < 0) g_curZ = 15;
    double wx0, wy0, wx1, wy1;
    double dLon0, dLat0, dLon1, dLat1;
    ToDisplayLonLat(minLon, maxLat, dLon0, dLat0);
    ToDisplayLonLat(maxLon, minLat, dLon1, dLat1);
    LonLatToWorld(dLon0, dLat0, g_curZ, wx0, wy0);
    LonLatToWorld(dLon1, dLat1, g_curZ, wx1, wy1);
    double spanX = max(wx1 - wx0, 1e-7);
    double spanY = max(wy1 - wy0, 1e-7);
    g_camX = (wx0 + wx1) / 2.0;
    g_camY = (wy0 + wy1) / 2.0;
    int mapH = g_clientH - TOOLBAR_H - STATUS_H;
    double availW = max(100, g_clientW - 100);
    double availH = max(100, mapH - 100);
    if (spanX < 1e-5 && spanY < 1e-5) g_scale = 256;
    else g_scale = max(16.0, min({availW / spanX, availH / spanY, 2048.0}));
}

void ResetView() {
    if (g_curZ < 0) { FitToVectors(); return; }
    int minX, maxX, minY, maxY;
    if (!GetLevelBounds(g_curZ, minX, maxX, minY, maxY)) { FitToVectors(); return; }
    int cols = maxX - minX + 1;
    int rows = maxY - minY + 1;
    g_camX = minX + cols / 2.0;
    g_camY = minY + rows / 2.0;
    int mapH = g_clientH - TOOLBAR_H - STATUS_H;
    double availW = max(100, g_clientW - 40);
    double availH = max(100, mapH - 40);
    g_scale = max(8.0, min({availW / cols, availH / rows, 1024.0}));
}

bool HasTileNear(int z, double wx, double wy) {
    int cx = (int)floor(wx), cy = (int)floor(wy);
    int64_t n = (int64_t)1 << z;
    for (auto& lay : g_layers) {
        if (!lay.visible) continue;
        for (int sub = 0; sub < 2; sub++) {
            auto& mp = sub == 0 ? lay.levels : lay.overlayLevels;
            auto it = mp.find(z);
            if (it == mp.end()) continue;
            TileLevel& L = it->second;
            for (int dx = -1; dx <= 1; dx++) {
                for (int dy = -1; dy <= 1; dy++) {
                    int tx = cx + dx, ty = cy + dy;
                    if (tx < 0 || ty < 0 || tx >= n || ty >= n) continue;
                    int origY = g_tms ? (int)(n - 1 - ty) : ty;
                    uint64_t tk = ((uint64_t)tx << 32) | (uint32_t)origY;
                    if (L.tiles.find(tk) != L.tiles.end()) return true;
                }
            }
        }
    }
    return false;
}

void MaybeAutoSwitch() {
    if (!g_autoSwitch || g_curZ < 0) return;
    vector<int> zs = AvailableLevels();
    if (zs.empty()) return;
    bool changed = false;
    while (g_scale > 512) {
        auto it = upper_bound(zs.begin(), zs.end(), g_curZ);
        if (it == zs.end()) break;
        int nz = *it;
        double mul = ldexp(1.0, nz - g_curZ);
        double nx = g_camX * mul, ny = g_camY * mul;
        if (!HasTileNear(nz, nx, ny)) break;
        g_scale /= mul; g_camX = nx; g_camY = ny; g_curZ = nz;
        changed = true;
    }
    while (g_scale < 128) {
        auto it = lower_bound(zs.begin(), zs.end(), g_curZ);
        if (it == zs.begin()) break;
        --it;
        int pz = *it;
        double div = ldexp(1.0, g_curZ - pz);
        double nx = g_camX / div, ny = g_camY / div;
        if (!HasTileNear(pz, nx, ny)) break;
        g_scale *= div; g_camX = nx; g_camY = ny; g_curZ = pz;
        changed = true;
    }
    if (changed) RefreshZoomSlider();
}

void SwitchToLevel(int nz) {
    if (nz == g_curZ) return;
    g_curZ = nz;
    ResetView();
    g_needRender = true;
    InvalidateRect(g_hwnd, NULL, FALSE);
}

void ZoomAt(int sx, int sy, double factor) {
    if (g_curZ < 0) return;
    int mapH = g_clientH - TOOLBAR_H - STATUS_H;
    double mx = sx - g_clientW / 2.0;
    double my = sy - mapH / 2.0;
    double oldScale = g_scale;
    double newScale = max(16.0, min(2048.0, oldScale * factor));
    if (fabs(newScale - oldScale) < 1e-6) return;
    double worldX = g_camX + mx / oldScale;
    double worldY = g_camY + my / oldScale;
    g_camX = worldX - mx / newScale;
    g_camY = worldY - my / newScale;
    g_scale = newScale;
    MaybeAutoSwitch();
    g_needRender = true;
    InvalidateRect(g_hwnd, NULL, FALSE);
}

// ================= 缓存 =================
void PruneCache(bool force = false) {
    EnterCriticalSection(&g_cacheCS);
    if (!force && g_cache.size() <= CACHE_MAX_ENTRIES && g_cacheBytes <= CACHE_BUDGET_BYTES) {
        LeaveCriticalSection(&g_cacheCS);
        return;
    }
    // 先淘汰本帧未使用的缓存项，再淘汰本帧最早使用的，避免内存峰值
    vector<pair<uint64_t, CacheKey>> arr;
    arr.reserve(g_cache.size());
    for (auto& kv : g_cache) {
        uint64_t pri = (kv.second.last == g_frameSeq ? (1ull << 32) : 0ull) | kv.second.last;
        arr.push_back({pri, kv.first});
    }
    sort(arr.begin(), arr.end(), [](const pair<uint64_t, CacheKey>& a, const pair<uint64_t, CacheKey>& b) {
        return a.first < b.first;
    });
    const uint64_t targetBytes = CACHE_BUDGET_BYTES / 10 * 9;
    const size_t targetEntries = CACHE_MAX_ENTRIES / 10 * 9;
    for (size_t i = 0; i < arr.size(); i++) {
        if (g_cache.size() <= targetEntries && g_cacheBytes <= targetBytes) break;
        auto it = g_cache.find(arr[i].second);
        if (it != g_cache.end()) {
            if (g_cacheBytes >= it->second.bytes) g_cacheBytes -= it->second.bytes;
            else g_cacheBytes = 0;
            delete it->second.bmp;
            g_cache.erase(it);
        }
    }
    LeaveCriticalSection(&g_cacheCS);
}

// ================= 相邻级别预取 =================
void PrefetchLevel(int z, double wx, double wy) {
    if (z < 0 || z > 28) return;
    int cx = (int)floor(wx), cy = (int)floor(wy);
    int64_t n = (int64_t)1 << z;
    EnterCriticalSection(&g_cacheCS);
    if (g_cache.size() > CACHE_MAX_ENTRIES / 2 || g_cacheBytes > CACHE_BUDGET_BYTES / 2) {
        LeaveCriticalSection(&g_cacheCS);
        return;
    }
    uint64_t gen = g_cacheGen;
    for (auto& lay : g_layers) {
        if (!lay.visible) continue;
        for (int sub = 0; sub < 2; sub++) {
            auto& mp = sub == 0 ? lay.levels : lay.overlayLevels;
            auto lit = mp.find(z);
            if (lit == mp.end()) continue;
            TileLevel& L = lit->second;
            for (int dx = -1; dx <= 1; dx++) {
                for (int dy = -1; dy <= 1; dy++) {
                    int tx = cx + dx, ty = cy + dy;
                    if (tx < 0 || ty < 0 || tx >= n || ty >= n) continue;
                    int origY = g_tms ? (int)(n - 1 - ty) : ty;
                    uint64_t tk = ((uint64_t)tx << 32) | (uint32_t)origY;
                    auto fit = L.tiles.find(tk);
                    if (fit == L.tiles.end()) continue;
                    CacheKey ck{lay.id, z, tx, origY, sub};
                    if (g_cache.find(ck) != g_cache.end()) continue;
                    CacheItem item;
                    item.last = g_frameSeq;
                    item.state = TILE_LOADING;
                    g_cache.emplace(ck, item);
                    EnqueueDecode(ck, fit->second, gen);
                }
            }
        }
    }
    LeaveCriticalSection(&g_cacheCS);
}

void PrefetchNeighbors() {
    if (!g_autoSwitch || g_curZ < 0) return;
    static DWORD lastTick = 0;
    DWORD now = GetTickCount();
    if (now - lastTick < 400) return;
    lastTick = now;
    EnterCriticalSection(&g_taskCS);
    bool pending = !g_tasks.empty();
    LeaveCriticalSection(&g_taskCS);
    if (pending) return;
    vector<int> zs = AvailableLevels();
    if (zs.empty()) return;
    auto it = upper_bound(zs.begin(), zs.end(), g_curZ);
    if (it != zs.end()) {
        int nz = *it;
        double mul = ldexp(1.0, nz - g_curZ);
        PrefetchLevel(nz, g_camX * mul, g_camY * mul);
    }
    it = lower_bound(zs.begin(), zs.end(), g_curZ);
    if (it != zs.begin()) {
        --it;
        int pz = *it;
        double div = ldexp(1.0, g_curZ - pz);
        PrefetchLevel(pz, g_camX / div, g_camY / div);
    }
}

// ================= 绘制 =================
void EnsureBackBuffer() {
    if (!g_backBuffer || g_backBufferW != g_clientW || g_backBufferH != g_clientH) {
        delete g_backBuffer;
        g_backBuffer = new Bitmap(g_clientW, g_clientH, PixelFormat32bppPARGB);
        g_backBufferW = g_clientW;
        g_backBufferH = g_clientH;
    }
}

void DrawLabelText(Graphics& g, float sx, float sy, const wstring& text, uint32_t color, Font& font) {
    if (text.empty()) return;
    RectF bound;
    g.MeasureString(text.c_str(), (INT)text.size(), &font, PointF(0, 0), &bound);
    float padX = 4, padY = 2;
    float tw = bound.Width + padX * 2;
    float th = bound.Height + padY * 2;
    float tx = sx + 8;
    float ty = sy - th - 6;
    if (tx + tw > g_clientW) tx = sx - tw - 8;
    if (ty < 0) ty = sy + 8;
    SolidBrush bg(Color(180, 0, 0, 0));
    g.FillRectangle(&bg, tx, ty, tw, th);
    Pen pen(Color(255, (color >> 16) & 255, (color >> 8) & 255, color & 255), 1.0f);
    g.DrawRectangle(&pen, tx, ty, tw, th);
    SolidBrush fg(Color(255, 255, 255, 255));
    g.DrawString(text.c_str(), (INT)text.size(), &font, PointF(tx + padX, ty + padY), &fg);
}

void DrawTiles(Graphics& g, int mapH) {
    if (g_curZ < 0) return;
    vector<MapLayer*> vis;
    for (auto& lay : g_layers) {
        if (lay.visible && (lay.levels.find(g_curZ) != lay.levels.end() ||
                            lay.overlayLevels.find(g_curZ) != lay.overlayLevels.end()))
            vis.push_back(&lay);
    }
    if (vis.empty() && !g_grid) return;

    double scale = g_scale;
    double camX = g_camX, camY = g_camY;
    int W = g_clientW, H = mapH;
    double halfW = W / (2.0 * scale), halfH = H / (2.0 * scale);
    int64_t ntiles = (int64_t)1 << g_curZ;
    int tx0 = (int)floor(camX - halfW) - 1;
    int tx1 = (int)ceil(camX + halfW) + 1;
    int ty0 = (int)floor(camY - halfH) - 1;
    int ty1 = (int)ceil(camY + halfH) + 1;
    if (tx0 < 0) tx0 = 0;
    if (ty0 < 0) ty0 = 0;
    if (tx1 >= ntiles) tx1 = (int)ntiles - 1;
    if (ty1 >= ntiles) ty1 = (int)ntiles - 1;

    g.SetInterpolationMode(scale >= 256 ? InterpolationModeNearestNeighbor : InterpolationModeLowQuality);

    EnterCriticalSection(&g_cacheCS);
    uint64_t gen = g_cacheGen;
    for (MapLayer* lay : vis) {
        bool useAlpha = lay->opacity < 0.999;
        ImageAttributes imgAttr;
        if (useAlpha) {
            ColorMatrix cm = {};
            cm.m[0][0] = cm.m[1][1] = cm.m[2][2] = cm.m[3][3] = 1.0f;
            cm.m[3][3] = (float)lay->opacity;
            imgAttr.SetColorMatrix(&cm);
        }
        auto drawTileSet = [&](TileLevel& L, int sub) {
            for (int tx = tx0; tx <= tx1; tx++) {
                for (int ty = ty0; ty <= ty1; ty++) {
                    int origY = g_tms ? (int)(ntiles - 1 - ty) : ty;
                    uint64_t tk = ((uint64_t)tx << 32) | (uint32_t)origY;
                    auto fit = L.tiles.find(tk);
                    if (fit == L.tiles.end()) continue;
                    // 用整数像素边界绘制，相邻瓦片共享同一条边，消除缩放/平移时的缝隙
                    int l = (int)lround((tx - camX) * scale + W / 2.0);
                    int t = (int)lround((ty - camY) * scale + H / 2.0);
                    int r = (int)lround((tx + 1 - camX) * scale + W / 2.0);
                    int b = (int)lround((ty + 1 - camY) * scale + H / 2.0);
                    CacheKey ck{lay->id, g_curZ, tx, origY, sub};
                    auto cit = g_cache.find(ck);
                    if (cit == g_cache.end()) {
                        CacheItem item;
                        item.last = g_frameSeq;
                        item.state = TILE_LOADING;
                        auto ins = g_cache.emplace(ck, item);
                        cit = ins.first;
                        EnqueueDecode(ck, fit->second, gen);
                    } else {
                        cit->second.last = g_frameSeq;
                    }
                    if (cit->second.state == TILE_READY && cit->second.bmp) {
                        if (useAlpha) {
                            Bitmap* bmp = cit->second.bmp;
                            g.DrawImage(bmp, Rect(l, t, r - l, b - t),
                                0, 0, bmp->GetWidth(), bmp->GetHeight(), UnitPixel, &imgAttr);
                        } else {
                            g.DrawImage(cit->second.bmp, Rect(l, t, r - l, b - t));
                        }
                    }
                    if (g_cache.size() > CACHE_MAX_ENTRIES || g_cacheBytes > CACHE_BUDGET_BYTES) {
                        PruneCache(true);
                    }
                }
            }
        };
        auto bit = lay->levels.find(g_curZ);
        if (bit != lay->levels.end()) drawTileSet(bit->second, 0);
        auto oit = lay->overlayLevels.find(g_curZ);
        if (oit != lay->overlayLevels.end()) drawTileSet(oit->second, 1);
    }
    if (g_grid) {
        Pen gp(Color(90, 120, 180, 255), 1.0f);
        for (int tx = tx0; tx <= tx1; tx++) {
            for (int ty = ty0; ty <= ty1; ty++) {
                int l = (int)lround((tx - camX) * scale + W / 2.0);
                int t = (int)lround((ty - camY) * scale + H / 2.0);
                int r = (int)lround((tx + 1 - camX) * scale + W / 2.0);
                int b = (int)lround((ty + 1 - camY) * scale + H / 2.0);
                g.DrawRectangle(&gp, l, t, r - l, b - t);
            }
        }
    }
    PruneCache();
    LeaveCriticalSection(&g_cacheCS);
}

void DrawFeatures(Graphics& g, int mapH) {
    if (g_curZ < 0) return;
    int W = g_clientW, H = mapH;
    double scale = g_scale, camX = g_camX, camY = g_camY;
    int z = g_curZ;

    auto project = [&](double lon, double lat, float& sx, float& sy) {
        double wx, wy, dlon, dlat;
        ToDisplayLonLat(lon, lat, dlon, dlat);
        LonLatToWorld(dlon, dlat, z, wx, wy);
        sx = (float)((wx - camX) * scale + W / 2.0);
        sy = (float)((wy - camY) * scale + H / 2.0);
    };

    if (g_showLines) {
        for (auto& line : g_lines) {
            if (line.coords.size() < 2) continue;
            vector<PointF> pts;
            pts.reserve(line.coords.size());
            for (auto& c : line.coords) {
                float sx, sy; project(c.first, c.second, sx, sy);
                pts.push_back(PointF(sx, sy));
            }
            Pen p(Color(255, (line.color >> 16) & 255, (line.color >> 8) & 255, line.color & 255), 2.5f);
            g.DrawLines(&p, pts.data(), (INT)pts.size());
        }
        for (auto& poly : g_polys) {
            for (auto& ring : poly.rings) {
                if (ring.size() < 3) continue;
                vector<PointF> pts;
                pts.reserve(ring.size());
                for (auto& c : ring) {
                    float sx, sy; project(c.first, c.second, sx, sy);
                    pts.push_back(PointF(sx, sy));
                }
                SolidBrush br(Color(50, (poly.color >> 16) & 255, (poly.color >> 8) & 255, poly.color & 255));
                g.FillPolygon(&br, pts.data(), (INT)pts.size());
                Pen p(Color(255, (poly.color >> 16) & 255, (poly.color >> 8) & 255, poly.color & 255), 2.0f);
                g.DrawPolygon(&p, pts.data(), (INT)pts.size());
            }
        }
    }

    for (auto& bl : g_boundaries) {
        if (!bl.visible) continue;
        for (auto& line : bl.lines) {
            if (line.coords.size() < 2) continue;
            vector<PointF> pts;
            pts.reserve(line.coords.size());
            for (auto& c : line.coords) {
                float sx, sy; project(c.first, c.second, sx, sy);
                pts.push_back(PointF(sx, sy));
            }
            Pen shadow(Color(180, 0, 0, 0), 5.5f);
            g.DrawLines(&shadow, pts.data(), (INT)pts.size());
            Pen bp(Color(255, 255, 82, 82), 3.0f);
            g.DrawLines(&bp, pts.data(), (INT)pts.size());
        }
    }

    if (g_showLabels) {
        for (auto& pt : g_points) {
            float sx, sy; project(pt.lon, pt.lat, sx, sy);
            if (sx < -50 || sx > W + 50 || sy < -50 || sy > H + 50) continue;
            float r = 4.5f;
            SolidBrush dot(Color(255, (pt.color >> 16) & 255, (pt.color >> 8) & 255, pt.color & 255));
            g.FillEllipse(&dot, sx - r, sy - r, r * 2, r * 2);
            Pen pen(Color(255, 0, 0, 0), 1.2f);
            g.DrawEllipse(&pen, sx - r, sy - r, r * 2, r * 2);
        }
    }
}

void FillRoundRect(Graphics& g, RectF r, float radius, Brush* fill, Pen* pen) {
    float d = radius * 2.0f;
    GraphicsPath path;
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
    path.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
    path.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
    path.CloseFigure();
    if (fill) g.FillPath(fill, &path);
    if (pen) g.DrawPath(pen, &path);
}

void DrawMeasure(Graphics& g, int mapH) {
    if (g_curZ < 0 || g_measurePts.empty()) return;
    int W = g_clientW, H = mapH;
    double scale = g_scale, camX = g_camX, camY = g_camY;
    int z = g_curZ;
    auto project = [&](double lon, double lat, float& sx, float& sy) {
        double wx, wy, dlon, dlat;
        ToDisplayLonLat(lon, lat, dlon, dlat);
        LonLatToWorld(dlon, dlat, z, wx, wy);
        sx = (float)((wx - camX) * scale + W / 2.0);
        sy = (float)((wy - camY) * scale + H / 2.0);
    };
    vector<PointF> pts;
    pts.reserve(g_measurePts.size());
    for (auto& c : g_measurePts) {
        float sx, sy; project(c.first, c.second, sx, sy);
        pts.push_back(PointF(sx, sy));
    }
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    if (g_lastMeasureArea && pts.size() >= 3) {
        SolidBrush fill(Color(64, 255, 214, 64));
        g.FillPolygon(&fill, pts.data(), (INT)pts.size());
    }
    if (pts.size() >= 2) {
        Pen shadow(Color(120, 0, 0, 0), 4.5f);
        Pen linePen(Color(255, 255, 214, 64), 2.5f);
        if (g_lastMeasureArea) {
            vector<PointF> closed = pts;
            closed.push_back(pts[0]);
            g.DrawLines(&shadow, closed.data(), (INT)closed.size());
            g.DrawLines(&linePen, closed.data(), (INT)closed.size());
        } else {
            g.DrawLines(&shadow, pts.data(), (INT)pts.size());
            g.DrawLines(&linePen, pts.data(), (INT)pts.size());
        }
    }
    for (size_t i = 0; i < pts.size(); i++) {
        float r = 5.0f;
        SolidBrush dot(i == 0 ? Color(255, 46, 160, 67) : Color(255, 255, 214, 64));
        g.FillEllipse(&dot, pts[i].X - r, pts[i].Y - r, r * 2, r * 2);
        Pen pen(Color(255, 15, 18, 22), 1.5f);
        g.DrawEllipse(&pen, pts[i].X - r, pts[i].Y - r, r * 2, r * 2);
    }
    g.SetSmoothingMode(SmoothingModeNone);
}

void DrawStatus(Graphics& g, int mapH) {
    SolidBrush bg(Color(255, 30, 34, 40));
    g.FillRectangle(&bg, 0, mapH, g_clientW, STATUS_H);
}

void LayoutToolbar() {
    g_tbItems.clear();
    auto add = [&](int id, const wchar_t* text, int x, int w) {
        TbItem it;
        it.id = id;
        it.x = x;
        it.w = w;
        it.label = text;
        g_tbItems.push_back(it);
    };
    // 1. 滑块在最左，- / + 紧挨滑块
    add(ID_VIEW_ZOOMOUT, L"－", 168, 28);
    add(ID_VIEW_ZOOMIN, L"＋", 200, 28);
    // 2. 图层组：添加图层 / 选择图层
    add(ID_BTN_ADD_LAYER, L"添加图层", 322, 70);
    add(ID_BTN_LAYERS, L"选择图层", 398, 70);
    // 3. 边界线组
    add(ID_BTN_BOUNDARY, L"边界线 ▾", 488, 76);
    // 4. 标签组：标签导入 / 保存 / 标签查找
    add(ID_FILE_IMPORT_VEC, L"标签导入", 584, 70);
    add(ID_BTN_SAVE, L"保存", 660, 48);
    add(ID_VIEW_LANDMARKS, L"标签查找", 714, 70);
    // 5. 工具组：测量 / 更多
    add(ID_BTN_MEASURE, g_areaMode ? L"测面中" : (g_measureMode ? L"测距中" : L"测量"), 804, 56);
    add(ID_BTN_MORE, L"更多 ▾", 868, 58);
}

bool TbButtonContains(int id, int px, int py) {
    for (auto& it : g_tbItems) {
        if (it.id == id) return px >= it.x && px < it.x + it.w && py >= 7 && py < 35;
    }
    return false;
}

bool TbInSlider(int px, int py) {
    return px >= TB_SLIDER_X - TB_SLIDER_PAD && px <= TB_SLIDER_X + TB_SLIDER_W + TB_SLIDER_PAD &&
           py >= 2 && py < TOOLBAR_H - 2;
}

int TbHitTest(int px, int py) {
    if (py < 0 || py >= TOOLBAR_H) return 0;
    LayoutToolbar();
    if (TbInSlider(px, py)) return ID_SLIDER_Z;
    for (auto& it : g_tbItems) {
        if (px >= it.x && px < it.x + it.w && py >= 7 && py < 35) return it.id;
    }
    return 0;
}

void SliderSetFromX(int px) {
    int n = (int)g_sliderLevels.size();
    if (n <= 0) return;
    float t = (px - (TB_SLIDER_X + TB_SLIDER_PAD)) / (float)(TB_SLIDER_W - 2 * TB_SLIDER_PAD);
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    int pos = n <= 1 ? 0 : (int)lround(t * (n - 1));
    if (pos < 0) pos = 0;
    if (pos >= n) pos = n - 1;
    if (pos < (int)g_sliderLevels.size()) SwitchToLevel(g_sliderLevels[pos]);
}

void InvalidateToolbar(HWND hwnd) {
    if (!hwnd) return;
    g_needOverlay = true;
    RECT r = {0, 0, g_clientW, TOOLBAR_H};
    InvalidateRect(hwnd, &r, FALSE);
}

void InvalidateStatus(HWND hwnd) {
    if (!hwnd) return;
    g_needOverlay = true;
    RECT r = {0, g_clientH - STATUS_H, g_clientW, g_clientH};
    InvalidateRect(hwnd, &r, FALSE);
}

void TbFillRound(HDC hdc, int l, int t, int r, int b, int rad, COLORREF fillCol, COLORREF borderCol) {
    if (r <= l || b <= t) return;
    HRGN rgn = CreateRoundRectRgn(l, t, r + 1, b + 1, rad, rad);
    HBRUSH br = CreateSolidBrush(fillCol);
    FillRgn(hdc, rgn, br);
    DeleteObject(br);
    HPEN pen = CreatePen(PS_SOLID, 1, borderCol);
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    RoundRect(hdc, l, t, r, b, rad, rad);
    SelectObject(hdc, oldBrush);
    SelectObject(hdc, oldPen);
    DeleteObject(pen);
    DeleteObject(rgn);
}

void DrawToolbar(HDC hdc) {
    LayoutToolbar();
    HBRUSH bgBr = CreateSolidBrush(RGB(27, 31, 38));
    RECT full = {0, 0, g_clientW, TOOLBAR_H};
    FillRect(hdc, &full, bgBr);
    DeleteObject(bgBr);
    HPEN linePen = CreatePen(PS_SOLID, 1, RGB(52, 60, 73));
    HGDIOBJ oldPen = SelectObject(hdc, linePen);
    MoveToEx(hdc, 0, TOOLBAR_H - 1, NULL);
    LineTo(hdc, g_clientW, TOOLBAR_H - 1);
    MoveToEx(hdc, 312, 10, NULL); LineTo(hdc, 312, TOOLBAR_H - 11);
    MoveToEx(hdc, 478, 10, NULL); LineTo(hdc, 478, TOOLBAR_H - 11);
    MoveToEx(hdc, 574, 10, NULL); LineTo(hdc, 574, TOOLBAR_H - 11);
    MoveToEx(hdc, 794, 10, NULL); LineTo(hdc, 794, TOOLBAR_H - 11);
    SelectObject(hdc, oldPen);
    DeleteObject(linePen);

    SetBkMode(hdc, TRANSPARENT);
    HFONT hFont = g_ctrlFont ? g_ctrlFont : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HGDIOBJ oldFont = SelectObject(hdc, hFont);

    auto drawText = [&](const wstring& s, int l, int t, int r, int b, COLORREF col, UINT fmt) {
        SetTextColor(hdc, col);
        RECT rc = {l, t, r, b};
        DrawTextW(hdc, s.c_str(), (int)s.size(), &rc, fmt | DT_SINGLELINE | DT_VCENTER);
    };

    wchar_t ztext[64];
    if (g_curZ >= 0) swprintf(ztext, 64, L"Z=%d", g_curZ);
    else swprintf(ztext, 64, L"未加载");
    drawText(ztext, 234, 0, 306, TOOLBAR_H, RGB(230, 237, 243), DT_LEFT);

    // ===== 滑块 =====
    int trackL = TB_SLIDER_X, trackR = TB_SLIDER_X + TB_SLIDER_W;
    int trackT = 18, trackB = 24;
    TbFillRound(hdc, trackL, trackT, trackR, trackB, 6, RGB(58, 68, 82), RGB(58, 68, 82));
    int n = (int)g_sliderLevels.size();
    int knobX = trackL + TB_SLIDER_PAD;
    bool enabled = n > 0;
    if (enabled) {
        int pos = 0;
        auto it = std::find(g_sliderLevels.begin(), g_sliderLevels.end(), g_curZ);
        if (it != g_sliderLevels.end()) pos = (int)(it - g_sliderLevels.begin());
        float t = n <= 1 ? 0.0f : (float)pos / (float)(n - 1);
        knobX = (int)lround(trackL + TB_SLIDER_PAD + (TB_SLIDER_W - 2 * TB_SLIDER_PAD) * t);
        if (knobX > trackL) {
            TbFillRound(hdc, trackL, trackT, knobX, trackB, 6, RGB(46, 160, 67), RGB(46, 160, 67));
        }
    }
    int knobR = (g_tbHover == ID_SLIDER_Z || g_tbSliderDrag) ? 8 : 7;
    int knobY = 21;
    HBRUSH knobBr = CreateSolidBrush(enabled ? RGB(230, 237, 243) : RGB(90, 102, 120));
    HPEN knobPen = CreatePen(PS_SOLID, 2, enabled ? RGB(46, 160, 67) : RGB(70, 82, 100));
    HGDIOBJ op = SelectObject(hdc, knobPen);
    HGDIOBJ ob = SelectObject(hdc, knobBr);
    Ellipse(hdc, knobX - knobR, knobY - knobR, knobX + knobR, knobY + knobR);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(knobBr);
    DeleteObject(knobPen);

    // ===== 按钮 =====
    for (auto& it : g_tbItems) {
        bool active = (it.id == ID_BTN_MEASURE && (g_measureMode || g_areaMode)) ||
                      (it.id == ID_BTN_BOUNDARY && AnyBoundaryVisible());
        bool hover = (g_tbHover == it.id);
        bool pressed = (g_tbPressed == it.id);
        bool isSave = (it.id == ID_BTN_SAVE);
        COLORREF bgCol, borderCol;
        if (isSave && !pressed) {
            bgCol = hover ? RGB(46, 160, 67) : RGB(35, 134, 54);
            borderCol = RGB(46, 160, 67);
        } else if (pressed) {
            bgCol = RGB(28, 36, 47);
            borderCol = RGB(70, 86, 108);
        } else if (active) {
            bgCol = RGB(29, 111, 66);
            borderCol = RGB(46, 160, 67);
        } else if (hover) {
            bgCol = RGB(57, 70, 87);
            borderCol = RGB(91, 107, 132);
        } else {
            bgCol = RGB(43, 52, 64);
            borderCol = RGB(68, 80, 99);
        }
        TbFillRound(hdc, it.x, 7, it.x + it.w, 35, 10, bgCol, borderCol);
        drawText(it.label, it.x, 7, it.x + it.w, 35, RGB(240, 246, 252), DT_CENTER);
    }

    if (g_clientW > 1160) {
        int vis = 0;
        for (auto& lay : g_layers) if (lay.visible) vis++;
        wchar_t info[192];
        wstring typeText = CurrentMapTypeSummary();
        swprintf(info, 192, L"%s · 图层 %d/%d · 瓦片 %d", typeText.c_str(), vis, (int)g_layers.size(), TotalTileCount());
        drawText(info, g_clientW - 360, 0, g_clientW - 14, TOOLBAR_H, RGB(126, 180, 126), DT_RIGHT);
    }
    SelectObject(hdc, oldFont);
}

void DrawLabelBoxGdi(HDC hdc, int sx, int sy, const wstring& text, COLORREF border,
                     int mapTop, int mapBottom, int rightLimit) {
    if (text.empty()) return;
    SIZE sz;
    GetTextExtentPoint32W(hdc, text.c_str(), (int)text.size(), &sz);
    int tw = sz.cx + 8, th = sz.cy + 4;
    int tx = sx + 8, ty = sy - th - 6;
    if (tx + tw > rightLimit) tx = sx - tw - 8;
    if (tx < 2) tx = 2;
    if (ty < mapTop + 2) ty = sy + 8;
    if (ty + th > mapBottom - 2) ty = max(mapTop + 2, mapBottom - 2 - th);
    RECT bg = {tx, ty, tx + tw, ty + th};
    HBRUSH b = CreateSolidBrush(RGB(16, 20, 26));
    FillRect(hdc, &bg, b);
    DeleteObject(b);
    HPEN p = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ op = SelectObject(hdc, p);
    HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
    Rectangle(hdc, tx, ty, tx + tw, ty + th);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(p);
    SetTextColor(hdc, RGB(255, 255, 255));
    RECT tr = {tx + 4, ty + 2, tx + tw - 4, ty + th - 2};
    DrawTextW(hdc, text.c_str(), (int)text.size(), &tr, DT_LEFT | DT_TOP | DT_SINGLELINE);
}

void DrawTextOverlays(HDC hdc, int mapTop, int mapH, bool includeStatus) {
    SetBkMode(hdc, TRANSPARENT);
    HFONT hFont = g_ctrlFont ? g_ctrlFont : (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    HGDIOBJ oldFont = SelectObject(hdc, hFont);
    int W = g_clientW, H = mapH;
    double scale = g_scale, camX = g_camX, camY = g_camY;
    int z = g_curZ;
    auto project = [&](double lon, double lat, float& sx, float& sy) {
        double wx, wy, dlon, dlat;
        ToDisplayLonLat(lon, lat, dlon, dlat);
        LonLatToWorld(dlon, dlat, z, wx, wy);
        sx = (float)((wx - camX) * scale + W / 2.0);
        sy = (float)((wy - camY) * scale + H / 2.0 + mapTop);
    };
    if (z >= 0) {
        // 地标文字
        if (g_showLabels && g_alwaysLabels && g_points.size() <= 500) {
            for (auto& pt : g_points) {
                float sx, sy;
                project(pt.lon, pt.lat, sx, sy);
                if (sx < -50 || sx > W + 50 || sy < mapTop - 50 || sy > mapTop + H + 50) continue;
                COLORREF col = RGB((pt.color >> 16) & 255, (pt.color >> 8) & 255, pt.color & 255);
                DrawLabelBoxGdi(hdc, (int)sx, (int)sy, pt.name, col, mapTop, mapTop + H, W);
            }
        }
        // 测距/面积文字
        if (!g_measurePts.empty()) {
            vector<PointF> pts;
            pts.reserve(g_measurePts.size());
            for (auto& c : g_measurePts) {
                float sx, sy;
                project(c.first, c.second, sx, sy);
                pts.push_back(PointF(sx, sy));
            }
            HFONT bf = g_boldFont ? g_boldFont : hFont;
            if (!g_lastMeasureArea) {
                for (size_t i = 1; i < pts.size(); i++) {
                    float len = hypotf(pts[i].X - pts[i - 1].X, pts[i].Y - pts[i - 1].Y);
                    if (len < 34.0f) continue;
                    double d = HaversineDist(g_measurePts[i - 1].first, g_measurePts[i - 1].second,
                        g_measurePts[i].first, g_measurePts[i].second);
                    int mx = (int)((pts[i - 1].X + pts[i].X) / 2.0f);
                    int my = (int)((pts[i - 1].Y + pts[i].Y) / 2.0f);
                    DrawLabelBoxGdi(hdc, mx, my, FormatDist(d), RGB(255, 214, 64), mapTop, mapTop + H, W);
                }
                if (pts.size() >= 2) {
                    HGDIOBJ old2 = SelectObject(hdc, bf);
                    wstring total = L"总长 " + FormatDist(MeasureTotal());
                    DrawLabelBoxGdi(hdc, (int)pts.back().X, (int)pts.back().Y + 4, total,
                        RGB(255, 214, 64), mapTop, mapTop + H, W);
                    SelectObject(hdc, old2);
                }
            } else if (pts.size() >= 3) {
                HGDIOBJ old2 = SelectObject(hdc, bf);
                int cx = 0, cy = 0;
                for (auto& p : pts) { cx += (int)p.X; cy += (int)p.Y; }
                cx /= (int)pts.size(); cy /= (int)pts.size();
                wstring area = L"面积 " + FormatArea(MeasureArea());
                DrawLabelBoxGdi(hdc, cx, cy, area, RGB(255, 214, 64), mapTop, mapTop + H, W);
                SelectObject(hdc, old2);
            }
        }
        // 框选拼接的选区预览
        if (includeStatus && g_stitchSelectMode && g_stitchDragging) {
            int mapH = g_clientH - TOOLBAR_H - STATUS_H;
            double wxA = g_camX + (g_stitchX0 - g_clientW / 2.0) / g_scale;
            double wyA = g_camY + (g_stitchY0 - mapH / 2.0) / g_scale;
            double wxB = g_camX + (g_stitchX1 - g_clientW / 2.0) / g_scale;
            double wyB = g_camY + (g_stitchY1 - mapH / 2.0) / g_scale;
            int64_t n = (int64_t)1 << z;
            int tx0 = (int)floor(min(wxA, wxB)), tx1 = (int)floor(max(wxA, wxB));
            int ty0 = (int)floor(min(wyA, wyB)), ty1 = (int)floor(max(wyA, wyB));
            if (tx0 < 0) tx0 = 0;
            if (ty0 < 0) ty0 = 0;
            if (tx1 >= n) tx1 = (int)n - 1;
            if (ty1 >= n) ty1 = (int)n - 1;
            if (tx0 <= tx1 && ty0 <= ty1) {
                int l = (int)lround((tx0 - camX) * scale + W / 2.0);
                int r = (int)lround((tx1 + 1 - camX) * scale + W / 2.0);
                int t = (int)lround((ty0 - camY) * scale + H / 2.0 + mapTop);
                int b = (int)lround((ty1 + 1 - camY) * scale + H / 2.0 + mapTop);
                HPEN sp = CreatePen(PS_SOLID, 2, RGB(46, 160, 67));
                HGDIOBJ op = SelectObject(hdc, sp);
                HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
                Rectangle(hdc, l, t, r, b);
                SelectObject(hdc, ob);
                SelectObject(hdc, op);
                DeleteObject(sp);
                wchar_t lbuf[128];
                swprintf(lbuf, 128, L"拼接选区  %d×%d 块 (Z=%d)", tx1 - tx0 + 1, ty1 - ty0 + 1, z);
                HFONT bf = g_boldFont ? g_boldFont : hFont;
                HGDIOBJ old2 = SelectObject(hdc, bf);
                DrawLabelBoxGdi(hdc, l + 8, t + 34, lbuf, RGB(46, 160, 67), mapTop, mapTop + H, W);
                SelectObject(hdc, old2);
            }
        }
        // 比例尺
        if (g_scale > 0 && H > 80) {
            double lon0 = 0, lat0 = 0;
            WorldToLonLat(z, camX, camY, lon0, lat0);
            double mpp = 40075016.686 * cos(lat0 * PI / 180.0) / ldexp(1.0, z) / g_scale;
            if (mpp > 0) {
                double target = mpp * 110.0;
                double p10 = pow(10.0, floor(log10(target)));
                double f = target / p10;
                double nice = f >= 5 ? 5 * p10 : (f >= 2 ? 2 * p10 : p10);
                int px = (int)lround(nice / mpp);
                if (px < 20) { nice = p10; px = max(14, (int)lround(nice / mpp)); }
                if (px > 220) px = 220;
                int bx = 14, by = mapTop + H - 34;
                RECT sbr = {bx - 6, by - 4, bx + px + 12, by + 24};
                HBRUSH sb = CreateSolidBrush(RGB(18, 22, 28));
                FillRect(hdc, &sbr, sb);
                DeleteObject(sb);
                HPEN sbp = CreatePen(PS_SOLID, 1, RGB(90, 104, 122));
                HGDIOBJ op = SelectObject(hdc, sbp);
                HGDIOBJ ob = SelectObject(hdc, GetStockObject(NULL_BRUSH));
                Rectangle(hdc, sbr.left, sbr.top, sbr.right, sbr.bottom);
                SelectObject(hdc, ob);
                SelectObject(hdc, op);
                DeleteObject(sbp);
                SetTextColor(hdc, RGB(230, 237, 243));
                wchar_t lbuf[64];
                if (nice >= 1000.0) swprintf(lbuf, 64, L"%.0f km", nice / 1000.0);
                else if (nice >= 1.0) swprintf(lbuf, 64, L"%.0f m", nice);
                else swprintf(lbuf, 64, L"%.2f m", nice);
                wstring label = lbuf;
                RECT lr = {bx, by - 2, bx + px + 8, by + 12};
                DrawTextW(hdc, label.c_str(), (int)label.size(), &lr, DT_LEFT | DT_TOP | DT_SINGLELINE);
                HPEN scalePen = CreatePen(PS_SOLID, 2, RGB(230, 237, 243));
                HGDIOBJ op2 = SelectObject(hdc, scalePen);
                MoveToEx(hdc, bx, by + 16, NULL); LineTo(hdc, bx + px, by + 16);
                MoveToEx(hdc, bx, by + 11, NULL); LineTo(hdc, bx, by + 21);
                MoveToEx(hdc, bx + px, by + 11, NULL); LineTo(hdc, bx + px, by + 21);
                SelectObject(hdc, op2);
                DeleteObject(scalePen);
            }
        }
    }
    if (includeStatus) {
        wchar_t buf[768];
        double lon = 0, lat = 0;
        if (z >= 0) WorldToLonLat(z, camX, camY, lon, lat);
        int tileCount = z >= 0 ? TileCountAtLevel(z) : 0;
        int visLayers = 0;
        for (auto& lay : g_layers) if (lay.visible) visLayers++;
        wchar_t mouseBuf[64] = {0};
        if (g_mouseInMap) swprintf(mouseBuf, 64, L" | 鼠标 %.5f, %.5f", g_mouseLon, g_mouseLat);
        swprintf(buf, 768,
            L"Z=%d | 相机 %.5f, %.5f%s | 当前级别瓦片 %d | 图层 %d/%d | 标签/线/面 %d | 缩放 %.0f",
            z, lon, lat, mouseBuf, tileCount, visLayers, (int)g_layers.size(),
            (int)(g_points.size() + g_lines.size() + g_polys.size()), g_scale);

        wstring measureText;
        bool hasResult = false;
        if (g_stitchSelectMode) {
            measureText = L"框选拼接：按住左键拖拽选择区块 · 右键/Esc 取消";
        } else if (g_lastMeasureArea && (!g_measurePts.empty() || g_areaMode)) {
            if (g_measurePts.size() >= 3) {
                hasResult = true;
                wchar_t mb[256];
                wstring area = FormatArea(MeasureArea());
                swprintf(mb, 256, L"面积 %s  (%d点)", area.c_str(), (int)g_measurePts.size());
                measureText = mb;
                if (g_measureMode) measureText += L"  · 右键结束";
            } else if (g_measurePts.size() >= 1) {
                wchar_t mb[128];
                swprintf(mb, 128, L"面积测量：已选 %d 点，继续左键点击", (int)g_measurePts.size());
                measureText = mb;
            } else if (g_measureMode) {
                measureText = L"面积测量：左键选点，右键结束";
            }
        } else {
            hasResult = g_measurePts.size() >= 2;
            if (hasResult) {
                wchar_t mb[256];
                wstring total = FormatDist(MeasureTotal());
                swprintf(mb, 256, L"测距总长 %s  (%d点/%d段)", total.c_str(),
                    (int)g_measurePts.size(), (int)g_measurePts.size() - 1);
                measureText = mb;
                if (g_measureMode) measureText += L"  · 右键结束";
            } else if (g_measurePts.size() == 1) {
                measureText = L"测距：已选 1 点，继续左键点击";
            } else if (g_measureMode) {
                measureText = L"测距模式：左键选点";
            }
        }

        int baseRight = g_clientW - 8;
        if (!measureText.empty()) {
            HFONT bf = g_boldFont ? g_boldFont : hFont;
            HGDIOBJ old2 = SelectObject(hdc, bf);
            SIZE msz;
            GetTextExtentPoint32W(hdc, measureText.c_str(), (int)measureText.size(), &msz);
            int mw = msz.cx;
            int rightL = max(8, g_clientW - 10 - mw);
            SetTextColor(hdc, hasResult ? RGB(255, 214, 64) : RGB(160, 220, 255));
            RECT mrc = {rightL, g_clientH - STATUS_H, g_clientW - 10, g_clientH};
            DrawTextW(hdc, measureText.c_str(), (int)measureText.size(), &mrc,
                DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            baseRight = max(8, rightL - 14);
            SelectObject(hdc, old2);
        }
        SetTextColor(hdc, RGB(200, 230, 200));
        RECT rc = {8, g_clientH - STATUS_H, baseRight, g_clientH};
        DrawTextW(hdc, buf, -1, &rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    SelectObject(hdc, oldFont);
}

void RenderToBackBuffer() {
    EnsureBackBuffer();
    if (!g_backBuffer) return;
    Graphics g(g_backBuffer);
    g.SetSmoothingMode(SmoothingModeNone);
    if (g_darkBg) g.Clear(Color(255, 24, 28, 34));
    else g.Clear(Color(255, 255, 255, 255));
    int mapH = g_clientH - TOOLBAR_H - STATUS_H;
    if (mapH < 1) mapH = 1;
    g_frameSeq++;
    GraphicsState st = g.Save();
    g.TranslateTransform(0, (float)TOOLBAR_H);
    if (g_curZ >= 0) DrawTiles(g, mapH);
    DrawFeatures(g, mapH);
    DrawMeasure(g, mapH);
    g.Restore(st);
    DrawStatus(g, g_clientH - STATUS_H);
    // 工具栏和文字覆盖层也画进后台缓冲，最后统一一次性贴到屏幕，避免拖动时闪烁
    HDC bhdc = g.GetHDC();
    DrawToolbar(bhdc);
    DrawTextOverlays(bhdc, TOOLBAR_H, mapH, true);
    g.ReleaseHDC(bhdc);
    PrefetchNeighbors();
}

void RenderOverlaysToBackBuffer() {
    if (!g_backBuffer) return;
    int mapH = g_clientH - TOOLBAR_H - STATUS_H;
    if (mapH < 1) mapH = 1;
    Graphics g(g_backBuffer);
    HDC bhdc = g.GetHDC();
    // 重画状态栏底色，避免文字变化时留下残影
    HBRUSH sb = CreateSolidBrush(RGB(30, 34, 40));
    RECT sr = {0, g_clientH - STATUS_H, g_clientW, g_clientH};
    FillRect(bhdc, &sr, sb);
    DeleteObject(sb);
    DrawToolbar(bhdc);
    DrawTextOverlays(bhdc, TOOLBAR_H, mapH, true);
    g.ReleaseHDC(bhdc);
}

// ================= 输入对话框 =================
INT_PTR CALLBACK InputDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam) {
    static InputDlgData* data = nullptr;
    if (msg == WM_INITDIALOG) {
        data = (InputDlgData*)lParam;
        SetDlgItemTextW(hDlg, 101, data->name.c_str());
        SetDlgItemTextW(hDlg, 102, data->desc.c_str());
        SetFocus(GetDlgItem(hDlg, 101));
        return FALSE;
    }
    if (msg == WM_COMMAND) {
        int id = LOWORD(wParam);
        if (id == IDOK) {
            wchar_t buf[1024];
            GetDlgItemTextW(hDlg, 101, buf, 1024);
            data->name = buf;
            GetDlgItemTextW(hDlg, 102, buf, 1024);
            data->desc = buf;
            data->ok = true;
            EndDialog(hDlg, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) {
            EndDialog(hDlg, IDCANCEL);
            return TRUE;
        }
    }
    return FALSE;
}

bool ShowInputDialog(HWND parent, InputDlgData& data) {
    vector<BYTE> buf;
    auto putWord = [&](WORD v) { buf.push_back(v & 0xFF); buf.push_back((v >> 8) & 0xFF); };
    auto putDword = [&](DWORD v) { for (int i = 0; i < 4; i++) buf.push_back((v >> (8 * i)) & 0xFF); };
    auto putWStr = [&](const wchar_t* s) { while (*s) putWord((WORD)*s++); putWord(0); };
    auto align4 = [&]() { while (buf.size() & 3) buf.push_back(0); };

    putDword(DS_MODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU);
    putDword(WS_EX_DLGMODALFRAME);
    putWord(6);
    putWord(0); putWord(0); putWord(280); putWord(180);
    putWord(0);
    putWord(0);
    putWStr(data.title.empty() ? L"标签信息" : data.title.c_str());

    auto addItem = [&](DWORD style, DWORD exStyle, short x, short y, short cx, short cy, WORD id, const wchar_t* cls, const wchar_t* title) {
        align4();
        putDword(style);
        putDword(exStyle);
        putWord(x); putWord(y); putWord(cx); putWord(cy);
        putWord(id);
        putWStr(cls);
        putWStr(title);
        putWord(0);
    };

    addItem(WS_CHILD | WS_VISIBLE, 0, 10, 12, 40, 12, 100, L"Static", L"名称:");
    addItem(WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 0, 55, 10, 200, 14, 101, L"Edit", L"");
    addItem(WS_CHILD | WS_VISIBLE, 0, 10, 34, 40, 12, 103, L"Static", L"描述:");
    addItem(WS_CHILD | WS_VISIBLE | WS_BORDER | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL, 0, 55, 32, 200, 80, 102, L"Edit", L"");
    addItem(WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 0, 90, 140, 50, 16, IDOK, L"Button", L"确定");
    addItem(WS_CHILD | WS_VISIBLE, 0, 160, 140, 50, 16, IDCANCEL, L"Button", L"取消");

    INT_PTR ret = DialogBoxIndirectParamW(g_hInst, (LPCDLGTEMPLATEW)buf.data(), parent, InputDlgProc, (LPARAM)&data);
    return ret == IDOK;
}

// ================= 地标列表 / 拼接对话框 =================
struct LandmarkDlgData {
    vector<int> filtered;
    bool changed = false;
    bool doLocate = false;
    int locateIdx = -1;
};

void RefreshLandmarkList(HWND hDlg, LandmarkDlgData& data) {
    wchar_t fbuf[256] = {0};
    GetDlgItemTextW(hDlg, 105, fbuf, 256);
    wstring filter = fbuf;
    for (auto& c : filter) c = (wchar_t)towlower(c);
    SendDlgItemMessageW(hDlg, 104, LB_RESETCONTENT, 0, 0);
    data.filtered.clear();
    for (int i = 0; i < (int)g_points.size(); i++) {
        wstring hay = g_points[i].name + L" " + g_points[i].desc;
        for (auto& c : hay) c = (wchar_t)towlower(c);
        if (!filter.empty() && hay.find(filter) == wstring::npos) continue;
        wstring item = g_points[i].name;
        if (!g_points[i].desc.empty()) item += L"  -  " + g_points[i].desc;
        SendDlgItemMessageW(hDlg, 104, LB_ADDSTRING, 0, (LPARAM)item.c_str());
        data.filtered.push_back(i);
    }
}

bool LocateLandmark(HWND hwnd, int idx) {
    if (idx < 0 || idx >= (int)g_points.size()) return false;
    if (g_curZ < 0) g_curZ = 15;
    double wx, wy, dlon, dlat;
    ToDisplayLonLat(g_points[idx].lon, g_points[idx].lat, dlon, dlat);
    LonLatToWorld(dlon, dlat, g_curZ, wx, wy);
    g_camX = wx;
    g_camY = wy;
    if (g_scale < 16 || g_scale > 2048) g_scale = 256;
    g_needRender = true;
    InvalidateRect(hwnd, NULL, FALSE);
    return true;
}

INT_PTR CALLBACK LandmarkDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam) {
    static LandmarkDlgData* data = nullptr;
    if (msg == WM_INITDIALOG) {
        data = (LandmarkDlgData*)lParam;
        RefreshLandmarkList(hDlg, *data);
        SetFocus(GetDlgItem(hDlg, 105));
        return FALSE;
    }
    if (msg == WM_COMMAND) {
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);
        if (id == 105 && code == EN_CHANGE) {
            RefreshLandmarkList(hDlg, *data);
            return TRUE;
        }
        if (id == 104 && code == LBN_DBLCLK) {
            int sel = (int)SendDlgItemMessageW(hDlg, 104, LB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < (int)data->filtered.size()) {
                data->locateIdx = data->filtered[sel];
                data->doLocate = true;
                EndDialog(hDlg, IDOK);
            }
            return TRUE;
        }
        if (id == IDOK) {
            int sel = (int)SendDlgItemMessageW(hDlg, 104, LB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < (int)data->filtered.size()) {
                data->locateIdx = data->filtered[sel];
                data->doLocate = true;
            }
            EndDialog(hDlg, IDOK);
            return TRUE;
        }
        if (id == 106) {
            int sel = (int)SendDlgItemMessageW(hDlg, 104, LB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < (int)data->filtered.size()) {
                int idx = data->filtered[sel];
                InputDlgData dd;
                dd.name = g_points[idx].name;
                dd.desc = g_points[idx].desc;
                if (ShowInputDialog(hDlg, dd)) {
                    PushUndo();
                    g_points[idx].name = dd.name;
                    g_points[idx].desc = dd.desc;
                    data->changed = true;
                    RefreshLandmarkList(hDlg, *data);
                    SendDlgItemMessageW(hDlg, 104, LB_SETCURSEL, sel, 0);
                }
            }
            return TRUE;
        }
        if (id == 107) {
            int sel = (int)SendDlgItemMessageW(hDlg, 104, LB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < (int)data->filtered.size()) {
                int idx = data->filtered[sel];
                if (MessageBoxW(hDlg, L"删除这个地标？", L"确认", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    PushUndo();
                    g_points.erase(g_points.begin() + idx);
                    data->changed = true;
                    RefreshLandmarkList(hDlg, *data);
                }
            }
            return TRUE;
        }
        if (id == IDCANCEL) {
            EndDialog(hDlg, IDCANCEL);
            return TRUE;
        }
    }
    return FALSE;
}

void ShowLandmarkList(HWND parent) {
    vector<BYTE> buf;
    auto putWord = [&](WORD v) { buf.push_back(v & 0xFF); buf.push_back((v >> 8) & 0xFF); };
    auto putDword = [&](DWORD v) { for (int i = 0; i < 4; i++) buf.push_back((v >> (8 * i)) & 0xFF); };
    auto putWStr = [&](const wchar_t* s) { while (*s) putWord((WORD)*s++); putWord(0); };
    auto align4 = [&]() { while (buf.size() & 3) buf.push_back(0); };
    putDword(DS_MODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU);
    putDword(WS_EX_DLGMODALFRAME);
    putWord(8);
    putWord(0); putWord(0); putWord(420); putWord(320);
    putWord(0); putWord(0);
    putWStr(L"地标列表");
    auto addItem = [&](DWORD style, DWORD exStyle, short x, short y, short cx, short cy, WORD id, const wchar_t* cls, const wchar_t* title) {
        align4();
        putDword(style); putDword(exStyle);
        putWord(x); putWord(y); putWord(cx); putWord(cy);
        putWord(id); putWStr(cls); putWStr(title); putWord(0);
    };
    addItem(WS_CHILD | WS_VISIBLE, 0, 10, 12, 34, 12, 100, L"Static", L"搜索:");
    addItem(WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL, 0, 48, 10, 360, 14, 105, L"Edit", L"");
    addItem(WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_BORDER | LBS_NOTIFY, 0, 10, 32, 398, 196, 104, L"ListBox", L"");
    addItem(WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 0, 10, 240, 58, 18, IDOK, L"Button", L"定位");
    addItem(WS_CHILD | WS_VISIBLE, 0, 76, 240, 58, 18, 106, L"Button", L"编辑");
    addItem(WS_CHILD | WS_VISIBLE, 0, 142, 240, 58, 18, 107, L"Button", L"删除");
    addItem(WS_CHILD | WS_VISIBLE, 0, 340, 240, 68, 18, IDCANCEL, L"Button", L"关闭");
    LandmarkDlgData data;
    /* data has extra fields */
    INT_PTR ret = DialogBoxIndirectParamW(g_hInst, (LPCDLGTEMPLATEW)buf.data(), parent, LandmarkDlgProc, (LPARAM)&data);
    if (ret == IDOK && data.doLocate) LocateLandmark(parent, data.locateIdx);
    if (data.changed) {
        g_needRender = true;
        InvalidateRect(parent, NULL, FALSE);
    }
}

// ================= 选择性拼接 PNG =================
struct StitchDlgData {
    vector<int> levels;
    int levelIdx = 0;
    vector<int> layerIndices;
    vector<wstring> layerNames;
    vector<bool> layerSel;
    bool includeVectors = true;
    bool includeMeasure = true;
    bool includeGrid = false;
    bool ok = false;
};

INT_PTR CALLBACK StitchDlgProc(HWND hDlg, UINT msg, WPARAM wParam, LPARAM lParam) {
    static StitchDlgData* data = nullptr;
    if (msg == WM_INITDIALOG) {
        data = (StitchDlgData*)lParam;
        for (int z : data->levels) {
            wchar_t t[64];
            swprintf(t, 64, L"第 %d 级 (%d 张)", z, TileCountAtLevel(z));
            SendDlgItemMessageW(hDlg, 101, CB_ADDSTRING, 0, (LPARAM)t);
        }
        SendDlgItemMessageW(hDlg, 101, CB_SETCURSEL, data->levelIdx, 0);
        for (size_t i = 0; i < data->layerNames.size(); i++) {
            SendDlgItemMessageW(hDlg, 102, LB_ADDSTRING, 0, (LPARAM)data->layerNames[i].c_str());
            SendDlgItemMessageW(hDlg, 102, LB_SETSEL, data->layerSel[i] ? TRUE : FALSE, (LPARAM)i);
        }
        CheckDlgButton(hDlg, 103, data->includeVectors ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, 104, data->includeMeasure ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hDlg, 105, data->includeGrid ? BST_CHECKED : BST_UNCHECKED);
        return TRUE;
    }
    if (msg == WM_COMMAND) {
        int id = LOWORD(wParam);
        if (id == IDOK) {
            int sel = (int)SendDlgItemMessageW(hDlg, 101, CB_GETCURSEL, 0, 0);
            data->levelIdx = sel >= 0 ? sel : 0;
            for (size_t i = 0; i < data->layerSel.size(); i++) {
                data->layerSel[i] = SendDlgItemMessageW(hDlg, 102, LB_GETSEL, i, 0) > 0;
            }
            data->includeVectors = IsDlgButtonChecked(hDlg, 103) == BST_CHECKED;
            data->includeMeasure = IsDlgButtonChecked(hDlg, 104) == BST_CHECKED;
            data->includeGrid = IsDlgButtonChecked(hDlg, 105) == BST_CHECKED;
            data->ok = true;
            EndDialog(hDlg, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) {
            EndDialog(hDlg, IDCANCEL);
            return TRUE;
        }
    }
    return FALSE;
}

bool ShowStitchDialog(HWND parent, StitchDlgData& data) {
    vector<BYTE> buf;
    auto putWord = [&](WORD v) { buf.push_back(v & 0xFF); buf.push_back((v >> 8) & 0xFF); };
    auto putDword = [&](DWORD v) { for (int i = 0; i < 4; i++) buf.push_back((v >> (8 * i)) & 0xFF); };
    auto putWStr = [&](const wchar_t* s) { while (*s) putWord((WORD)*s++); putWord(0); };
    auto align4 = [&]() { while (buf.size() & 3) buf.push_back(0); };
    putDword(DS_MODALFRAME | WS_POPUP | WS_CAPTION | WS_SYSMENU);
    putDword(WS_EX_DLGMODALFRAME);
    putWord(8);
    putWord(0); putWord(0); putWord(360); putWord(280);
    putWord(0); putWord(0);
    putWStr(L"拼接选项");
    auto addItem = [&](DWORD style, DWORD exStyle, short x, short y, short cx, short cy, WORD id, const wchar_t* cls, const wchar_t* title) {
        align4();
        putDword(style); putDword(exStyle);
        putWord(x); putWord(y); putWord(cx); putWord(cy);
        putWord(id); putWStr(cls); putWStr(title); putWord(0);
    };
    addItem(WS_CHILD | WS_VISIBLE, 0, 12, 14, 32, 12, 110, L"Static", L"级别:");
    addItem(WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL, 0, 50, 12, 160, 100, 101, L"ComboBox", L"");
    addItem(WS_CHILD | WS_VISIBLE, 0, 12, 38, 60, 12, 111, L"Static", L"选择图层（可多选）:");
    addItem(WS_CHILD | WS_VISIBLE | WS_VSCROLL | WS_BORDER | LBS_MULTIPLESEL | LBS_NOINTEGRALHEIGHT, 0, 12, 56, 336, 120, 102, L"ListBox", L"");
    addItem(WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, 186, 150, 14, 103, L"Button", L"包含地标/轨迹/面");
    addItem(WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 176, 186, 130, 14, 104, L"Button", L"包含测距/面积");
    addItem(WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 12, 206, 150, 14, 105, L"Button", L"包含瓦片网格");
    addItem(WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 0, 12, 236, 70, 18, IDOK, L"Button", L"开始拼接");
    addItem(WS_CHILD | WS_VISIBLE, 0, 94, 236, 70, 18, IDCANCEL, L"Button", L"取消");
    return DialogBoxIndirectParamW(g_hInst, (LPCDLGTEMPLATEW)buf.data(), parent, StitchDlgProc, (LPARAM)&data) == IDOK && data.ok;
}

// ================= 文件夹/文件对话框 =================
wstring BrowseFolder(HWND hwnd) {
    BROWSEINFOW bi = {};
    bi.hwndOwner = hwnd;
    bi.lpszTitle = L"选择包含 5、6、7…20 的总文件夹";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return L"";
    wchar_t path[MAX_PATH];
    bool ok = SHGetPathFromIDListW(pidl, path);
    CoTaskMemFree(pidl);
    return ok ? path : L"";
}

vector<wstring> OpenVectorFiles(HWND hwnd) {
    vector<wstring> out;
    wchar_t buf[32768] = {0};
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"KML/GPX 文件\0*.kml;*.gpx\0所有文件\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 32768;
    ofn.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn)) return out;
    wchar_t* p = buf;
    wstring first = p;
    p += first.size() + 1;
    if (*p == 0) {
        out.push_back(first);
    } else {
        while (*p) {
            wstring name = p;
            out.push_back(first + L"\\" + name);
            p += name.size() + 1;
        }
    }
    return out;
}

wstring SaveFileDialog(HWND hwnd, const wchar_t* filter, const wchar_t* defExt, const wchar_t* defName) {
    wchar_t buf[MAX_PATH];
    wcsncpy(buf, defName, MAX_PATH - 1);
    buf[MAX_PATH - 1] = 0;
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_HIDEREADONLY;
    ofn.lpstrDefExt = defExt;
    if (!GetSaveFileNameW(&ofn)) return L"";
    return buf;
}

// ================= 解析 KML/GPX =================
void ParseKml(const wstring& text) {
    size_t pos = 0;
    while (true) {
        size_t p = text.find(L"<Placemark", pos);
        if (p == wstring::npos) break;
        size_t e = text.find(L"</Placemark>", p);
        if (e == wstring::npos) break;
        wstring block = text.substr(p, e - p);
        pos = e + 12;

        wstring name = XmlUnescape(GetTagContent(block, L"name"));
        wstring desc = XmlUnescape(GetTagContent(block, L"description"));

        size_t pointPos = block.find(L"<Point");
        size_t linePos = block.find(L"<LineString");
        size_t polyPos = block.find(L"<Polygon");

        if (pointPos != wstring::npos) {
            wstring c = GetTagContent(block, L"coordinates");
            auto cs = ParseCoordsText(c);
            if (!cs.empty()) AddPoint(cs[0].first, cs[0].second, name, desc, L"KML", false);
        } else if (linePos != wstring::npos) {
            wstring c = GetTagContent(block, L"coordinates");
            auto cs = ParseCoordsText(c);
            if (cs.size() >= 2) AddLine(cs, name, desc, L"KML");
        } else if (polyPos != wstring::npos) {
            vector<vector<pair<double,double>>> rings;
            size_t cp = 0;
            while ((cp = block.find(L"<coordinates>", cp)) != wstring::npos) {
                size_t ce = block.find(L"</coordinates>", cp);
                if (ce == wstring::npos) break;
                wstring c = block.substr(cp + 13, ce - cp - 13);
                auto cs = ParseCoordsText(c);
                if (cs.size() >= 3) rings.push_back(cs);
                cp = ce + 14;
            }
            if (!rings.empty()) AddPoly(rings, name, desc, L"KML");
        }
    }
}

void ParseGpx(const wstring& text) {
    // wpt
    size_t pos = 0;
    while (true) {
        size_t p = text.find(L"<wpt", pos);
        if (p == wstring::npos) break;
        size_t gt = text.find(L'>', p);
        if (gt == wstring::npos) break;
        wstring tag = text.substr(p, gt - p);
        bool selfClose = (gt > 0 && text[gt - 1] == L'/');
        double lat = _wtof(GetAttr(tag, L"lat").c_str());
        double lon = _wtof(GetAttr(tag, L"lon").c_str());
        wstring name, desc;
        if (!selfClose) {
            size_t e = text.find(L"</wpt>", gt);
            if (e == wstring::npos) break;
            wstring block = text.substr(gt + 1, e - gt - 1);
            name = XmlUnescape(GetTagContent(block, L"name"));
            desc = XmlUnescape(GetTagContent(block, L"desc"));
            pos = e + 6;
        } else {
            pos = gt + 1;
        }
        if (isfinite(lat) && isfinite(lon) && (lat != 0 || lon != 0))
            AddPoint(lon, lat, name, desc, L"GPX", false);
    }

    // trkpt -> 合并成轨迹
    vector<pair<double,double>> cur;
    pos = 0;
    while (true) {
        size_t p = text.find(L"<trkpt", pos);
        if (p == wstring::npos) break;
        size_t gt = text.find(L'>', p);
        if (gt == wstring::npos) break;
        wstring tag = text.substr(p, gt - p);
        double lat = _wtof(GetAttr(tag, L"lat").c_str());
        double lon = _wtof(GetAttr(tag, L"lon").c_str());
        bool selfClose = (gt > 0 && text[gt - 1] == L'/');
        if (!selfClose) {
            size_t e = text.find(L"</trkpt>", gt);
            if (e == wstring::npos) break;
            pos = e + 8;
        } else {
            pos = gt + 1;
        }
        if (isfinite(lat) && isfinite(lon)) cur.push_back({lon, lat});
    }
    if (cur.size() >= 2) AddLine(cur, L"轨迹", L"", L"GPX");

    // rtept
    cur.clear();
    pos = 0;
    while (true) {
        size_t p = text.find(L"<rtept", pos);
        if (p == wstring::npos) break;
        size_t gt = text.find(L'>', p);
        if (gt == wstring::npos) break;
        wstring tag = text.substr(p, gt - p);
        double lat = _wtof(GetAttr(tag, L"lat").c_str());
        double lon = _wtof(GetAttr(tag, L"lon").c_str());
        bool selfClose = (gt > 0 && text[gt - 1] == L'/');
        if (!selfClose) {
            size_t e = text.find(L"</rtept>", gt);
            if (e == wstring::npos) break;
            pos = e + 8;
        } else {
            pos = gt + 1;
        }
        if (isfinite(lat) && isfinite(lon)) cur.push_back({lon, lat});
    }
    if (cur.size() >= 2) AddLine(cur, L"路线", L"", L"GPX");
}

// ================= 导出 =================
wstring BuildKml() {
    wstring s = L"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<kml xmlns=\"http://www.opengis.net/kml/2.2\"><Document><name>离线地图标签</name>\n";
    for (auto& p : g_points) {
        s += L"<Placemark><name>"; s += XmlEscape(p.name); s += L"</name>";
        if (!p.desc.empty()) { s += L"<description>"; s += XmlEscape(p.desc); s += L"</description>"; }
        wchar_t buf[256];
        swprintf(buf, 256, L"<Point><coordinates>%.7f,%.7f,0</coordinates></Point></Placemark>\n", p.lon, p.lat);
        s += buf;
    }
    for (auto& l : g_lines) {
        s += L"<Placemark><name>"; s += XmlEscape(l.name.empty() ? L"轨迹" : l.name); s += L"</name><LineString><coordinates>";
        for (size_t i = 0; i < l.coords.size(); i++) {
            wchar_t buf[64];
            swprintf(buf, 64, L"%.7f,%.7f,0", l.coords[i].first, l.coords[i].second);
            if (i) s += L" ";
            s += buf;
        }
        s += L"</coordinates></LineString></Placemark>\n";
    }
    for (auto& poly : g_polys) {
        s += L"<Placemark><name>"; s += XmlEscape(poly.name.empty() ? L"面" : poly.name); s += L"</name><Polygon>";
        for (auto& ring : poly.rings) {
            s += L"<outerBoundaryIs><LinearRing><coordinates>";
            for (size_t i = 0; i < ring.size(); i++) {
                wchar_t buf[64];
                swprintf(buf, 64, L"%.7f,%.7f,0", ring[i].first, ring[i].second);
                if (i) s += L" ";
                s += buf;
            }
            s += L"</coordinates></LinearRing></outerBoundaryIs>";
        }
        s += L"</Polygon></Placemark>\n";
    }
    s += L"</Document></kml>\n";
    return s;
}

wstring BuildGpx() {
    wstring s = L"<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<gpx version=\"1.1\" creator=\"OfflineMap\" xmlns=\"http://www.topografix.com/GPX/1/1\">\n";
    for (auto& p : g_points) {
        wchar_t buf[256];
        swprintf(buf, 256, L"<wpt lat=\"%.7f\" lon=\"%.7f\"><name>", p.lat, p.lon);
        s += buf;
        s += XmlEscape(p.name);
        s += L"</name>";
        if (!p.desc.empty()) { s += L"<desc>"; s += XmlEscape(p.desc); s += L"</desc>"; }
        s += L"</wpt>\n";
    }
    for (auto& l : g_lines) {
        s += L"<trk><name>"; s += XmlEscape(l.name.empty() ? L"轨迹" : l.name); s += L"</name><trkseg>\n";
        for (auto& c : l.coords) {
            wchar_t buf[128];
            swprintf(buf, 128, L"<trkpt lat=\"%.7f\" lon=\"%.7f\"/>\n", c.second, c.first);
            s += buf;
        }
        s += L"</trkseg></trk>\n";
    }
    for (auto& poly : g_polys) {
        for (auto& ring : poly.rings) {
            s += L"<trk><name>"; s += XmlEscape(poly.name.empty() ? L"面" : poly.name); s += L"</name><trkseg>\n";
            for (auto& c : ring) {
                wchar_t buf[128];
                swprintf(buf, 128, L"<trkpt lat=\"%.7f\" lon=\"%.7f\"/>\n", c.second, c.first);
                s += buf;
            }
            if (!ring.empty()) {
                auto& c = ring[0];
                wchar_t buf[128];
                swprintf(buf, 128, L"<trkpt lat=\"%.7f\" lon=\"%.7f\"/>\n", c.second, c.first);
                s += buf;
            }
            s += L"</trkseg></trk>\n";
        }
    }
    s += L"</gpx>\n";
    return s;
}

bool SaveFeaturesInteractive(HWND hwnd) {
    if (g_points.empty() && g_lines.empty() && g_polys.empty()) {
        MessageBoxW(hwnd, L"没有可保存的地标/轨迹", L"提示", MB_OK);
        return false;
    }
    wstring path = SaveFileDialog(hwnd, L"GPX 文件\0*.gpx\0KML 文件\0*.kml\0", L"gpx", L"地标数据.gpx");
    if (path.empty()) return false;
    wstring ext = GetExtLower(path);
    bool ok = (ext == L".kml") ? SaveTextFileUtf8(path, BuildKml()) : SaveTextFileUtf8(path, BuildGpx());
    if (ok) MessageBoxW(hwnd, L"保存成功", L"提示", MB_OK);
    else MessageBoxW(hwnd, L"保存失败", L"提示", MB_OK | MB_ICONERROR);
    return ok;
}

int GetEncoderClsid(const WCHAR* format, CLSID* pClsid) {
    UINT num = 0, size = 0;
    GetImageEncodersSize(&num, &size);
    if (size == 0) return -1;
    vector<BYTE> buf(size);
    ImageCodecInfo* pInfo = (ImageCodecInfo*)buf.data();
    GetImageEncoders(num, size, pInfo);
    for (UINT j = 0; j < num; j++) {
        if (wcscmp(pInfo[j].MimeType, format) == 0) {
            *pClsid = pInfo[j].Clsid;
            return (int)j;
        }
    }
    return -1;
}

void ExportPng(HWND hwnd) {
    if (g_curZ < 0) { MessageBoxW(hwnd, L"请先加载瓦片或标签", L"提示", MB_OK); return; }
    wstring path = SaveFileDialog(hwnd, L"PNG 图片\0*.png\0", L"png", L"离线地图.png");
    if (path.empty()) return;
    int mapH = g_clientH - TOOLBAR_H - STATUS_H;
    if (mapH < 1) return;
    Bitmap bmp(g_clientW, mapH, PixelFormat32bppPARGB);
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeNone);
    if (g_darkBg) g.Clear(Color(255, 24, 28, 34));
    else g.Clear(Color(255, 255, 255, 255));
    if (g_curZ >= 0) DrawTiles(g, mapH);
    DrawFeatures(g, mapH);
    DrawMeasure(g, mapH);
    HDC outHdc = g.GetHDC();
    DrawTextOverlays(outHdc, 0, mapH, false);
    g.ReleaseHDC(outHdc);
    CLSID clsid;
    if (GetEncoderClsid(L"image/png", &clsid) >= 0) {
        bmp.Save(path.c_str(), &clsid, NULL);
        MessageBoxW(hwnd, L"导出成功", L"提示", MB_OK);
    }
}

// ================= 选择性拼接整图 PNG =================
void FinishStitchSelection(HWND hwnd);

void StartStitchSelection(HWND hwnd) {
    if (g_curZ < 0) {
        MessageBoxW(hwnd, L"请先加载瓦片地图", L"提示", MB_OK);
        return;
    }
    g_stitchSelectMode = true;
    g_stitchDragging = false;
    g_stitchSelValid = false;
    SetCursor(LoadCursor(NULL, IDC_CROSS));
    g_needRender = true;
    InvalidateRect(hwnd, NULL, FALSE);
}

void ExportStitchPng(HWND hwnd) {
    if (!g_stitchSelValid) {
        StartStitchSelection(hwnd);
        return;
    }
    vector<int> levels = AvailableLevels();
    if (levels.empty()) {
        MessageBoxW(hwnd, L"请先加载瓦片图层", L"提示", MB_OK);
        return;
    }
    int selZ = g_stitchSelZ;
    double swx0 = g_stitchWx0, swy0 = g_stitchWy0, swx1 = g_stitchWx1, swy1 = g_stitchWy1;
    StitchDlgData dd;
    dd.levels = levels;
    dd.levelIdx = 0;
    auto it = std::find(levels.begin(), levels.end(), selZ);
    if (it != levels.end()) dd.levelIdx = (int)(it - levels.begin());
    for (int i = 0; i < (int)g_layers.size(); i++) {
        dd.layerIndices.push_back(i);
        dd.layerNames.push_back(g_layers[i].name);
        dd.layerSel.push_back(g_layers[i].visible);
    }
    if (!ShowStitchDialog(hwnd, dd)) {
        g_stitchSelValid = false;
        g_needRender = true;
        InvalidateRect(hwnd, NULL, FALSE);
        return;
    }
    g_stitchSelValid = false;
    g_needRender = true;
    InvalidateRect(hwnd, NULL, FALSE);

    int z = dd.levels[dd.levelIdx];
    int64_t n = (int64_t)1 << z;
    double f = ldexp(1.0, z - selZ);
    int minX = (int)floor(swx0 * f);
    int maxX = (int)ceil(swx1 * f) - 1;
    int minY = (int)floor(swy0 * f);
    int maxY = (int)ceil(swy1 * f) - 1;
    if (minX < 0) minX = 0;
    if (minY < 0) minY = 0;
    if (maxX >= n) maxX = (int)n - 1;
    if (maxY >= n) maxY = (int)n - 1;
    if (minX > maxX || minY > maxY) {
        MessageBoxW(hwnd, L"选区无效", L"提示", MB_OK);
        return;
    }
    bool anyLayerHasLevel = false;
    wstring firstTile;
    for (size_t k = 0; k < dd.layerIndices.size(); k++) {
        if (!dd.layerSel[k]) continue;
        MapLayer& lay = g_layers[dd.layerIndices[k]];
        for (int sub = 0; sub < 2; sub++) {
            auto& mp = sub == 0 ? lay.levels : lay.overlayLevels;
            auto lit = mp.find(z);
            if (lit == mp.end()) continue;
            anyLayerHasLevel = true;
            if (firstTile.empty() && !lit->second.tiles.empty()) firstTile = lit->second.tiles.begin()->second;
        }
    }
    if (!anyLayerHasLevel) {
        MessageBoxW(hwnd, L"所选图层在该级别没有瓦片", L"提示", MB_OK);
        return;
    }
    int tileSize = 256;
    if (!firstTile.empty()) {
        Bitmap probe(firstTile.c_str());
        if (probe.GetLastStatus() == Ok && probe.GetWidth() > 0 && probe.GetHeight() > 0)
            tileSize = max((int)probe.GetWidth(), (int)probe.GetHeight());
    }
    int cols = maxX - minX + 1;
    int rows = maxY - minY + 1;
    int imgW = cols * tileSize;
    int imgH = rows * tileSize;
    if (imgW <= 0 || imgH <= 0 || imgW > 16384 || imgH > 16384 ||
        (int64_t)imgW * imgH > 36000000LL) {
        wchar_t msg[256];
        swprintf(msg, 256, L"拼接尺寸过大（%d × %d 像素）。\n请选择更低的级别或减少图层。", imgW, imgH);
        MessageBoxW(hwnd, msg, L"提示", MB_OK | MB_ICONWARNING);
        return;
    }
    wstring path = SaveFileDialog(hwnd, L"PNG 图片\0*.png\0", L"png", L"拼接地图.png");
    if (path.empty()) return;

    SetCursor(LoadCursor(NULL, IDC_WAIT));
    Bitmap canvas(imgW, imgH, PixelFormat32bppPARGB);
    Graphics cg(&canvas);
    cg.SetSmoothingMode(SmoothingModeNone);
    if (g_darkBg) cg.Clear(Color(255, 24, 28, 34));
    else cg.Clear(Color(255, 255, 255, 255));

    for (size_t k = 0; k < dd.layerIndices.size(); k++) {
        if (!dd.layerSel[k]) continue;
        MapLayer& lay = g_layers[dd.layerIndices[k]];
        bool useAlpha = lay.opacity < 0.999;
        ImageAttributes ia;
        if (useAlpha) {
            ColorMatrix cm = {};
            cm.m[0][0] = cm.m[1][1] = cm.m[2][2] = cm.m[3][3] = 1.0f;
            cm.m[3][3] = (float)lay.opacity;
            ia.SetColorMatrix(&cm);
        }
        for (int sub = 0; sub < 2; sub++) {
            auto& mp = sub == 0 ? lay.levels : lay.overlayLevels;
            auto lit = mp.find(z);
            if (lit == mp.end()) continue;
            TileLevel& L = lit->second;
            for (auto& kv : L.tiles) {
                int tx = (int)(kv.first >> 32);
                int origY = (int)(kv.first & 0xffffffffu);
                int dispY = g_tms ? (int)(n - 1 - origY) : origY;
                int dx = (tx - minX) * tileSize;
                int dy = (dispY - minY) * tileSize;
                Bitmap* bmp = new Bitmap(kv.second.c_str());
                if (bmp->GetLastStatus() == Ok && bmp->GetWidth() > 0) {
                    if (useAlpha)
                        cg.DrawImage(bmp, Rect(dx, dy, tileSize, tileSize), 0, 0, bmp->GetWidth(), bmp->GetHeight(), UnitPixel, &ia);
                    else
                        cg.DrawImage(bmp, Rect(dx, dy, tileSize, tileSize));
                }
                delete bmp;
            }
        }
    }
    if (dd.includeGrid) {
        Pen gp(Color(90, 120, 180, 255), 1.0f);
        for (int c = 0; c <= cols; c++)
            cg.DrawLine(&gp, c * tileSize, 0, c * tileSize, imgH);
        for (int r = 0; r <= rows; r++)
            cg.DrawLine(&gp, 0, r * tileSize, imgW, r * tileSize);
    }

    // 临时切换为拼接视图以绘制矢量/测距/文字
    int saveW = g_clientW, saveH = g_clientH, saveZ = g_curZ;
    double saveCamX = g_camX, saveCamY = g_camY, saveScale = g_scale;
    vector<PtFeature> savePts = g_points;
    vector<LineFeature> saveLines = g_lines;
    vector<PolyFeature> savePolys = g_polys;
    vector<pair<double,double>> saveMeasure = g_measurePts;
    g_clientW = imgW;
    g_clientH = imgH;
    g_curZ = z;
    g_camX = minX + cols / 2.0;
    g_camY = minY + rows / 2.0;
    g_scale = tileSize;
    if (!dd.includeVectors) { g_points.clear(); g_lines.clear(); g_polys.clear(); }
    if (!dd.includeMeasure) g_measurePts.clear();
    if (dd.includeVectors || dd.includeMeasure) {
        DrawFeatures(cg, imgH);
        DrawMeasure(cg, imgH);
        HDC outHdc = cg.GetHDC();
        DrawTextOverlays(outHdc, 0, imgH, false);
        cg.ReleaseHDC(outHdc);
    }
    g_clientW = saveW; g_clientH = saveH; g_curZ = saveZ;
    g_camX = saveCamX; g_camY = saveCamY; g_scale = saveScale;
    g_points = savePts; g_lines = saveLines; g_polys = savePolys; g_measurePts = saveMeasure;

    CLSID clsid;
    SetCursor(LoadCursor(NULL, IDC_ARROW));
    if (GetEncoderClsid(L"image/png", &clsid) >= 0 && canvas.Save(path.c_str(), &clsid, NULL) == Ok)
        MessageBoxW(hwnd, L"拼接导出成功", L"提示", MB_OK);
    else
        MessageBoxW(hwnd, L"拼接导出失败", L"提示", MB_OK | MB_ICONERROR);
}

void FinishStitchSelection(HWND hwnd) {
    if (g_curZ < 0) return;
    int mapH = g_clientH - TOOLBAR_H - STATUS_H;
    double wxA = g_camX + (g_stitchX0 - g_clientW / 2.0) / g_scale;
    double wyA = g_camY + (g_stitchY0 - mapH / 2.0) / g_scale;
    double wxB = g_camX + (g_stitchX1 - g_clientW / 2.0) / g_scale;
    double wyB = g_camY + (g_stitchY1 - mapH / 2.0) / g_scale;
    int64_t n = (int64_t)1 << g_curZ;
    int tx0 = (int)floor(min(wxA, wxB)), tx1 = (int)floor(max(wxA, wxB));
    int ty0 = (int)floor(min(wyA, wyB)), ty1 = (int)floor(max(wyA, wyB));
    if (tx0 < 0) tx0 = 0;
    if (ty0 < 0) ty0 = 0;
    if (tx1 >= n) tx1 = (int)n - 1;
    if (ty1 >= n) ty1 = (int)n - 1;
    g_stitchDragging = false;
    if (tx0 > tx1 || ty0 > ty1) return;
    g_stitchSelZ = g_curZ;
    g_stitchWx0 = tx0;
    g_stitchWx1 = tx1 + 1;
    g_stitchWy0 = ty0;
    g_stitchWy1 = ty1 + 1;
    g_stitchSelValid = true;
    g_stitchSelectMode = false;
    ExportStitchPng(hwnd);
}

// ================= 命中检测 =================
int FindPointAtScreen(int sx, int sy) {
    if (g_curZ < 0) return -1;
    int mapH = g_clientH - TOOLBAR_H - STATUS_H;
    double scale = g_scale, camX = g_camX, camY = g_camY;
    int z = g_curZ;
    int best = -1;
    double bestD2 = 12.0 * 12.0;
    for (int i = 0; i < (int)g_points.size(); i++) {
        double wx, wy, dlon, dlat;
        ToDisplayLonLat(g_points[i].lon, g_points[i].lat, dlon, dlat);
        LonLatToWorld(dlon, dlat, z, wx, wy);
        double px = (wx - camX) * scale + g_clientW / 2.0;
        double py = (wy - camY) * scale + mapH / 2.0;
        double dx = px - sx, dy = py - sy;
        double d2 = dx * dx + dy * dy;
        if (d2 < bestD2) { bestD2 = d2; best = i; }
    }
    return best;
}

int FindMeasureNodeAt(int sx, int sy) {
    if (g_curZ < 0) return -1;
    int mapH = g_clientH - TOOLBAR_H - STATUS_H;
    double scale = g_scale, camX = g_camX, camY = g_camY;
    int z = g_curZ;
    int best = -1;
    double bestD2 = 10.0 * 10.0;
    for (int i = 0; i < (int)g_measurePts.size(); i++) {
        double wx, wy, dlon, dlat;
        ToDisplayLonLat(g_measurePts[i].first, g_measurePts[i].second, dlon, dlat);
        LonLatToWorld(dlon, dlat, z, wx, wy);
        double px = (wx - camX) * scale + g_clientW / 2.0;
        double py = (wy - camY) * scale + mapH / 2.0;
        double dx = px - sx, dy = py - sy;
        double d2 = dx * dx + dy * dy;
        if (d2 < bestD2) { bestD2 = d2; best = i; }
    }
    return best;
}

// ================= 菜单 =================
void InvalidateToolbar(HWND hwnd);

void SyncMeasureButton() {
    InvalidateToolbar(g_hwnd);
}

void UpdateMenuChecks(HWND hwnd) {
    SyncMeasureButton();
    HMENU hMenu = GetMenu(hwnd);
    if (!hMenu) return;
    CheckMenuItem(hMenu, ID_VIEW_AUTOSWITCH, MF_BYCOMMAND | (g_autoSwitch ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, ID_VIEW_TMS, MF_BYCOMMAND | (g_tms ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, ID_VIEW_GRID, MF_BYCOMMAND | (g_grid ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, ID_VIEW_LABELS, MF_BYCOMMAND | (g_showLabels ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, ID_VIEW_BG, MF_BYCOMMAND | (g_darkBg ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, ID_VIEW_GCJFIX, MF_BYCOMMAND | (g_gcjFix ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, ID_LABEL_ADD, MF_BYCOMMAND | (g_addMode ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, ID_TOOL_MEASURE, MF_BYCOMMAND | (g_measureMode ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, ID_TOOL_AREA, MF_BYCOMMAND | (g_areaMode ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, ID_TOOL_UNIT_METRIC, MF_BYCOMMAND | (g_measureUnit == 0 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, ID_TOOL_UNIT_KM, MF_BYCOMMAND | (g_measureUnit == 1 ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu, ID_TOOL_UNIT_NMI, MF_BYCOMMAND | (g_measureUnit == 2 ? MF_CHECKED : MF_UNCHECKED));
}

int LayerTileCount(const MapLayer& lay) {
    int n = 0;
    for (auto& kv : lay.levels) n += kv.second.count;
    for (auto& kv : lay.overlayLevels) n += kv.second.count;
    return n;
}

POINT GetToolbarItemBottomScreen(HWND hwnd, int id) {
    LayoutToolbar();
    for (auto& it : g_tbItems) {
        if (it.id == id) {
            POINT p = {it.x, TOOLBAR_H};
            ClientToScreen(hwnd, &p);
            return p;
        }
    }
    RECT rc;
    GetWindowRect(hwnd, &rc);
    POINT p = {rc.left, rc.top + TOOLBAR_H};
    return p;
}

void ShowMoreMenu(HWND hwnd) {
    POINT pt = GetToolbarItemBottomScreen(hwnd, ID_BTN_MORE);
    HMENU h = CreatePopupMenu();
    AppendMenuW(h, MF_STRING, ID_TOOL_AREA, L"面积测量(&A)");
    AppendMenuW(h, MF_STRING, ID_TOOL_MEASURE_COPY, L"复制测量结果(&C)\tCtrl+C");
    AppendMenuW(h, MF_SEPARATOR, 0, NULL);
    AppendMenuW(h, MF_STRING | (g_measureUnit == 0 ? MF_CHECKED : 0), ID_TOOL_UNIT_METRIC, L"单位：公制自动 (m/km)");
    AppendMenuW(h, MF_STRING | (g_measureUnit == 1 ? MF_CHECKED : 0), ID_TOOL_UNIT_KM, L"单位：固定公里 (km)");
    AppendMenuW(h, MF_STRING | (g_measureUnit == 2 ? MF_CHECKED : 0), ID_TOOL_UNIT_NMI, L"单位：海里 (nm)");
    AppendMenuW(h, MF_SEPARATOR, 0, NULL);
    AppendMenuW(h, MF_STRING, ID_VIEW_LANDMARKS, L"地标列表 / 搜索(&L)\tCtrl+L");
    AppendMenuW(h, MF_STRING, ID_FILE_IMPORT_VEC, L"导入 KML/GPX(&I)...");
    AppendMenuW(h, MF_STRING, ID_FILE_IMPORT_BOUNDARY, L"导入边界线 KML(&B)...");
    AppendMenuW(h, MF_SEPARATOR, 0, NULL);
    AppendMenuW(h, MF_STRING, ID_VIEW_FIT, L"适合窗口(&F)\tR");
    AppendMenuW(h, MF_STRING | (g_gcjFix ? MF_CHECKED : 0), ID_VIEW_GCJFIX, L"WGS84→GCJ-02 坐标纠偏");
    AppendMenuW(h, MF_SEPARATOR, 0, NULL);
    AppendMenuW(h, MF_STRING, ID_VIEW_BOOKMARK_ADD, L"添加当前视图书签(&K)\tCtrl+B");
    AppendMenuW(h, MF_STRING, ID_VIEW_FULLSCREEN, L"全屏(&F)\tF11");
    AppendMenuW(h, MF_STRING, ID_HELP_KEYS, L"快捷键说明(&H)\tF1");
    SetForegroundWindow(hwnd);
    int cmd = (int)TrackPopupMenu(h, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
        pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(h);
    if (cmd) SendMessageW(hwnd, WM_COMMAND, (WPARAM)cmd, 0);
}

void AddLayerInteractive(HWND hwnd) {
    wstring folder = BrowseFolder(hwnd);
    if (folder.empty()) return;
    SetCursor(LoadCursor(NULL, IDC_WAIT));
    bool first = false;
    bool ok = AddTileLayer(folder, &first);
    SetCursor(LoadCursor(NULL, IDC_ARROW));
    if (!ok) {
        MessageBoxW(hwnd, L"没识别到 z/x/y 瓦片图片", L"提示", MB_OK);
        return;
    }
    vector<int> zs = AvailableLevels();
    if (!zs.empty() && (first || g_curZ < 0 || std::find(zs.begin(), zs.end(), g_curZ) == zs.end())) {
        // 最小级别开始，避免一次性加载大量瓦片
        g_curZ = zs.front();
    }
    ResetView();
    RefreshZoomSlider();
    g_needRender = true;
    InvalidateRect(hwnd, NULL, FALSE);
}

void ShowLayerMenu(HWND hwnd) {
    HMENU h = CreatePopupMenu();
    if (g_layers.empty()) {
        AppendMenuW(h, MF_STRING | MF_GRAYED, 0, L"(暂无图层)");
    } else {
        for (int i = 0; i < (int)g_layers.size(); i++) {
            MapLayer& lay = g_layers[i];
            wstring label = lay.name + L" [" + LayerTypeName(lay) + L"]" +
                L"  (" + to_wstring(LayerTileCount(lay)) + L"张)";
            AppendMenuW(h, MF_STRING | (lay.visible ? MF_CHECKED : MF_UNCHECKED),
                ID_LAYER_TOGGLE_BASE + i, label.c_str());
        }
        AppendMenuW(h, MF_SEPARATOR, 0, NULL);
        HMENU hDel = CreatePopupMenu();
        for (int i = 0; i < (int)g_layers.size(); i++) {
            AppendMenuW(hDel, MF_STRING, ID_LAYER_DELETE_BASE + i, g_layers[i].name.c_str());
        }
        HMENU hUp = CreatePopupMenu();
        HMENU hDown = CreatePopupMenu();
        HMENU hOp = CreatePopupMenu();
        for (int i = 0; i < (int)g_layers.size(); i++) {
            wchar_t pct[32];
            swprintf(pct, 32, L" (%.0f%%)", g_layers[i].opacity * 100.0);
            wstring opLabel = g_layers[i].name + pct;
            AppendMenuW(hUp, MF_STRING, ID_LAYER_UP_BASE + i, g_layers[i].name.c_str());
            AppendMenuW(hDown, MF_STRING, ID_LAYER_DOWN_BASE + i, g_layers[i].name.c_str());
            AppendMenuW(hOp, MF_STRING, ID_LAYER_OPACITY_BASE + i, opLabel.c_str());
        }
        AppendMenuW(h, MF_POPUP, (UINT_PTR)hUp, L"上移图层");
        AppendMenuW(h, MF_POPUP, (UINT_PTR)hDown, L"下移图层");
        AppendMenuW(h, MF_POPUP, (UINT_PTR)hOp, L"图层透明度");
        AppendMenuW(h, MF_POPUP, (UINT_PTR)hDel, L"删除图层");
        AppendMenuW(h, MF_STRING, ID_LAYER_CLEAR_ALL, L"清除全部图层");
    }
    POINT pt = GetToolbarItemBottomScreen(hwnd, ID_BTN_LAYERS);
    SetForegroundWindow(hwnd);
    int cmd = (int)TrackPopupMenu(h, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
        pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(h);

    if (cmd == ID_LAYER_CLEAR_ALL) {
        if (g_layers.empty()) return;
        if (MessageBoxW(hwnd, L"确定清除全部瓦片图层？", L"确认", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
        g_layers.clear();
        ClearCache();
        g_curZ = -1;
        RefreshZoomSlider();
        g_needRender = true;
        InvalidateRect(hwnd, NULL, FALSE);
    } else if (cmd >= ID_LAYER_TOGGLE_BASE && cmd < ID_LAYER_TOGGLE_BASE + 100) {
        int idx = cmd - ID_LAYER_TOGGLE_BASE;
        if (idx < 0 || idx >= (int)g_layers.size()) return;
        g_layers[idx].visible = !g_layers[idx].visible;
        vector<int> zs = AvailableLevels();
        if (!zs.empty() && std::find(zs.begin(), zs.end(), g_curZ) == zs.end()) {
            g_curZ = zs.front();
            ResetView();
        }
        RefreshZoomSlider();
        g_needRender = true;
        InvalidateRect(hwnd, NULL, FALSE);
    } else if (cmd >= ID_LAYER_DELETE_BASE && cmd < ID_LAYER_DELETE_BASE + 100) {
        int idx = cmd - ID_LAYER_DELETE_BASE;
        if (idx >= 0 && idx < (int)g_layers.size()) {
            DeleteLayer(idx);
        }
    } else if (cmd >= ID_LAYER_UP_BASE && cmd < ID_LAYER_UP_BASE + 100) {
        int idx = cmd - ID_LAYER_UP_BASE;
        if (idx >= 0 && idx + 1 < (int)g_layers.size()) {
            swap(g_layers[idx], g_layers[idx + 1]);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
        }
    } else if (cmd >= ID_LAYER_DOWN_BASE && cmd < ID_LAYER_DOWN_BASE + 100) {
        int idx = cmd - ID_LAYER_DOWN_BASE;
        if (idx > 0 && idx < (int)g_layers.size()) {
            swap(g_layers[idx], g_layers[idx - 1]);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
        }
    } else if (cmd >= ID_LAYER_OPACITY_BASE && cmd < ID_LAYER_OPACITY_BASE + 100) {
        int idx = cmd - ID_LAYER_OPACITY_BASE;
        if (idx >= 0 && idx < (int)g_layers.size()) {
            InputDlgData dd;
            dd.title = L"图层透明度 (0-100)";
            wchar_t pct[32];
            swprintf(pct, 32, L"%.0f", g_layers[idx].opacity * 100.0);
            dd.name = pct;
            if (ShowInputDialog(hwnd, dd)) {
                double v = _wtof(dd.name.c_str());
                if (v < 0) v = 0;
                if (v > 100) v = 100;
                g_layers[idx].opacity = v / 100.0;
                g_needRender = true;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
    }
}

void PopulateBookmarkMenu() {
    if (!g_hBookmarkMenu) return;
    while (GetMenuItemCount(g_hBookmarkMenu) > 0)
        DeleteMenu(g_hBookmarkMenu, 0, MF_BYPOSITION);
    int count = (int)min<size_t>(g_bookmarks.size(), 50);
    for (int i = 0; i < count; i++) {
        wstring label = g_bookmarks[i].name;
        wchar_t zt[32];
        swprintf(zt, 32, L"  [Z=%d]", g_bookmarks[i].z);
        label += zt;
        AppendMenuW(g_hBookmarkMenu, MF_STRING, ID_BOOKMARK_FIRST + i, label.c_str());
    }
    if (count > 0) AppendMenuW(g_hBookmarkMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(g_hBookmarkMenu, MF_STRING, ID_VIEW_BOOKMARK_ADD, L"添加当前视图(&A)\tCtrl+B");
    if (count > 0) AppendMenuW(g_hBookmarkMenu, MF_STRING, ID_BOOKMARK_CLEAR, L"清空书签");
}

void AddBookmarkInteractive(HWND hwnd) {
    if (g_curZ < 0) {
        MessageBoxW(hwnd, L"请先打开地图", L"提示", MB_OK);
        return;
    }
    InputDlgData dd;
    dd.title = L"添加视图书签";
    wchar_t name[128];
    swprintf(name, 128, L"书签 %d (Z=%d)", (int)g_bookmarks.size() + 1, g_curZ);
    dd.name = name;
    if (!ShowInputDialog(hwnd, dd)) return;
    ViewBookmark b;
    b.name = dd.name.empty() ? wstring(name) : dd.name;
    b.z = g_curZ;
    b.camX = g_camX; b.camY = g_camY; b.scale = g_scale;
    g_bookmarks.push_back(b);
}

void GotoBookmark(HWND hwnd, int i) {
    if (i < 0 || i >= (int)g_bookmarks.size()) return;
    auto& b = g_bookmarks[i];
    g_curZ = b.z;
    g_camX = b.camX; g_camY = b.camY; g_scale = b.scale;
    RefreshZoomSlider();
    g_needRender = true;
    InvalidateRect(hwnd, NULL, FALSE);
}

void ToggleFullscreen(HWND hwnd) {
    if (!g_fullscreen) {
        g_savedWinStyle = GetWindowLongPtr(hwnd, GWL_STYLE);
        GetWindowRect(hwnd, &g_savedWinRect);
        MONITORINFO mi = {};
        mi.cbSize = sizeof(mi);
        GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongPtrW(hwnd, GWL_STYLE, g_savedWinStyle & ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU));
        SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
            mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
            SWP_FRAMECHANGED);
        g_fullscreen = true;
    } else {
        SetWindowLongPtrW(hwnd, GWL_STYLE, g_savedWinStyle);
        SetWindowPos(hwnd, NULL, g_savedWinRect.left, g_savedWinRect.top,
            g_savedWinRect.right - g_savedWinRect.left, g_savedWinRect.bottom - g_savedWinRect.top,
            SWP_FRAMECHANGED | SWP_NOZORDER);
        g_fullscreen = false;
    }
}

void ShowShortcutHelp(HWND hwnd) {
    const wchar_t* help =
        L"快捷键说明\n\n"
        L"滚轮：以鼠标位置为中心缩放\n"
        L"左键拖动：平移地图\n"
        L"方向键：平移地图    + / -：缩放    R：适合窗口\n"
        L"F11：全屏 / 退出全屏    F1：本说明\n"
        L"Ctrl+S：保存地标/轨迹    Ctrl+L：地标列表/搜索\n"
        L"Ctrl+Z / Ctrl+Y：撤销 / 重做\n"
        L"Ctrl+B：添加当前视图书签\n"
        L"Ctrl+C：复制测距/面积结果\n"
        L"测距/面积模式下：\n"
        L"  左键：添加节点    拖动节点：微调位置\n"
        L"  双击节点：删除该节点    Backspace：撤销上一个节点\n"
        L"  右键：结束     Esc：退出并清除\n"
        L"右键地图：添加/编辑/删除地标\n"
        L"可直接拖入 KML/GPX 文件或瓦片文件夹";
    MessageBoxW(hwnd, help, L"快捷键说明", MB_OK | MB_ICONINFORMATION);
}

void ImportDroppedFiles(HWND hwnd, HDROP hDrop) {
    UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, NULL, 0);
    bool anyTile = false, anyVec = false;
    bool pushedUndo = false;
    for (UINT i = 0; i < count; i++) {
        wchar_t path[MAX_PATH];
        if (!DragQueryFileW(hDrop, i, path, MAX_PATH)) continue;
        DWORD attr = GetFileAttributesW(path);
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
            if (AddTileLayer(path)) anyTile = true;
        } else {
            wstring ext = GetExtLower(path);
            if (ext != L".kml" && ext != L".gpx") continue;
            vector<BYTE> bytes = ReadAllBytes(path);
            if (bytes.empty()) continue;
            if (!pushedUndo) { PushUndo(); pushedUndo = true; }
            wstring text = BytesToWString(bytes);
            if (ext == L".kml") ParseKml(text);
            else ParseGpx(text);
            anyVec = true;
        }
    }
    DragFinish(hDrop);
    if (anyTile) {
        vector<int> zs = AvailableLevels();
        if (!zs.empty() && (g_curZ < 0 || std::find(zs.begin(), zs.end(), g_curZ) == zs.end()))
            g_curZ = zs.front();
        ResetView();
        RefreshZoomSlider();
    }
    if (anyVec && g_curZ < 0) {
        g_curZ = 15;
        FitToVectors();
    }
    if (anyTile || anyVec) {
        g_needRender = true;
        InvalidateRect(hwnd, NULL, FALSE);
    }
}

wstring FileBaseNameNoExt(const wstring& path) {
    wstring name = BaseNameOf(path);
    size_t dot = name.rfind(L'.');
    if (dot != wstring::npos && dot > 0) name = name.substr(0, dot);
    return name;
}

bool LoadBoundaryFile(const wstring& path, bool visible) {
    vector<BYTE> bytes = ReadAllBytes(path);
    if (bytes.empty()) return false;
    wstring text = BytesToWString(bytes);
    wstring ext = GetExtLower(path);
    BoundaryLayer bl;
    bl.name = FileBaseNameNoExt(path);
    bl.path = path;
    bl.visible = visible;
    g_currentBoundaryTarget = &bl;
    g_parseToBoundary = true;
    if (ext == L".kml") ParseKml(text);
    else if (ext == L".gpx") ParseGpx(text);
    g_parseToBoundary = false;
    g_currentBoundaryTarget = nullptr;
    if (bl.lines.empty()) return false;
    for (auto& old : g_boundaries) {
        if (old.path == path || old.name == bl.name) {
            old = bl;
            return true;
        }
    }
    g_boundaries.push_back(std::move(bl));
    return true;
}

int LoadBoundaryPath(const wstring& path, bool visible) {
    int loaded = 0;
    if (DirExistsW(path)) {
        vector<wstring> files;
        wstring pattern = path + L"\\*";
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                wstring ext = GetExtLower(fd.cFileName);
                if (ext == L".kml" || ext == L".gpx")
                    files.push_back(path + L"\\" + fd.cFileName);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        sort(files.begin(), files.end());
        for (auto& f : files) if (LoadBoundaryFile(f, visible)) loaded++;
    } else {
        if (LoadBoundaryFile(path, visible)) loaded = 1;
    }
    return loaded;
}

bool AnyBoundaryVisible() {
    for (auto& bl : g_boundaries)
        if (bl.visible && !bl.lines.empty()) return true;
    return false;
}

void PopulateBoundaryMenu(HMENU h) {
    while (GetMenuItemCount(h) > 0) DeleteMenu(h, 0, MF_BYPOSITION);
    if (g_boundaries.empty()) {
        AppendMenuW(h, MF_STRING | MF_GRAYED, 0, L"(未加载边界文件)");
    } else {
        for (int i = 0; i < (int)g_boundaries.size() && i < 90; i++) {
            AppendMenuW(h, MF_STRING | (g_boundaries[i].visible ? MF_CHECKED : MF_UNCHECKED),
                ID_BOUNDARY_TOGGLE_BASE + i, g_boundaries[i].name.c_str());
        }
        AppendMenuW(h, MF_SEPARATOR, 0, NULL);
        AppendMenuW(h, MF_STRING, ID_BOUNDARY_SHOW_ALL, L"全部显示");
        AppendMenuW(h, MF_STRING, ID_BOUNDARY_HIDE_ALL, L"全部隐藏");
        AppendMenuW(h, MF_STRING, ID_BOUNDARY_CLEAR_ALL, L"清除全部边界线");
        AppendMenuW(h, MF_SEPARATOR, 0, NULL);
    }
    AppendMenuW(h, MF_STRING, ID_FILE_IMPORT_BOUNDARY, L"导入边界线 KML(&B)...");
}

void ShowBoundaryMenu(HWND hwnd) {
    HMENU h = CreatePopupMenu();
    PopulateBoundaryMenu(h);
    POINT pt = GetToolbarItemBottomScreen(hwnd, ID_BTN_BOUNDARY);
    SetForegroundWindow(hwnd);
    int cmd = (int)TrackPopupMenu(h, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN,
        pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(h);
    if (cmd) SendMessageW(hwnd, WM_COMMAND, (WPARAM)cmd, 0);
}

void ImportBoundaryFiles(HWND hwnd) {
    auto files = OpenVectorFiles(hwnd);
    if (files.empty()) return;
    size_t before = g_boundaries.size();
    int loaded = 0;
    for (auto& f : files) if (LoadBoundaryFile(f, true)) loaded++;
    if (loaded > 0 || g_boundaries.size() > before) {
        UpdateMenuChecks(hwnd);
        g_needRender = true;
        InvalidateRect(hwnd, NULL, FALSE);
    } else {
        MessageBoxW(hwnd, L"没有导入到边界线", L"提示", MB_OK);
    }
}

// ================= 配置文件自动加载（mapviewer.ini） =================
wstring TrimW(const wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) a++;
    while (b > a && iswspace(s[b - 1])) b--;
    return s.substr(a, b - a);
}

wstring LowerW(wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

bool ConfigBool(const wstring& v, bool defVal) {
    wstring s = LowerW(TrimW(v));
    if (s.empty()) return defVal;
    if (s == L"1" || s == L"true" || s == L"yes" || s == L"on") return true;
    if (s == L"0" || s == L"false" || s == L"no" || s == L"off") return false;
    return defVal;
}

bool IsAbsPathW(const wstring& p) {
    if (p.size() >= 2 && p[1] == L':') return true;
    if (p.size() >= 2 && (p[0] == L'\\' || p[0] == L'/') && (p[1] == L'\\' || p[1] == L'/')) return true;
    if (!p.empty() && (p[0] == L'\\' || p[0] == L'/')) return true;
    return false;
}

wstring ResolveConfigPath(const wstring& raw) {
    wstring p = TrimW(raw);
    for (auto& c : p) if (c == L'/') c = L'\\';
    if (IsAbsPathW(p)) return p;
    return GetExeDir() + L"\\" + p;
}

void LoadConfigAndAutoOpen() {
    wstring iniPath = GetExeDir() + L"\\mapviewer.ini";
    if (GetFileAttributesW(iniPath.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    vector<BYTE> bytes = ReadAllBytes(iniPath);
    if (bytes.empty()) return;
    wstring text = BytesToWString(bytes);
    map<wstring, wstring> general;
    map<int, wstring> layerPaths;
    map<int, wstring> boundaryPaths;
    wstring section;
    int autoKey = 0;
    size_t pos = 0;
    while (pos <= text.size()) {
        size_t nl = text.find(L'\n', pos);
        wstring line = (nl == wstring::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = (nl == wstring::npos) ? text.size() + 1 : nl + 1;
        line = TrimW(line);
        if (line.empty() || line[0] == L'#' || line[0] == L';') continue;
        if (line.front() == L'[' && line.back() == L']') {
            section = LowerW(TrimW(line.substr(1, line.size() - 2)));
            continue;
        }
        size_t eq = line.find(L'=');
        if (eq == wstring::npos) continue;
        wstring key = LowerW(TrimW(line.substr(0, eq)));
        wstring val = TrimW(line.substr(eq + 1));
        if (section == L"general") {
            general[key] = val;
        } else if (section == L"layers") {
            int k = _wtoi(key.c_str());
            if (k <= 0) k = ++autoKey;
            layerPaths[k] = val;
        } else if (section == L"boundaries") {
            int k = _wtoi(key.c_str());
            if (k <= 0) k = ++autoKey;
            boundaryPaths[k] = val;
        }
    }
    if (general.count(L"autoload") && !ConfigBool(general[L"autoload"], true)) return;

    auto getBool = [&](const wchar_t* key, bool defVal) {
        auto it = general.find(key);
        return it == general.end() ? defVal : ConfigBool(it->second, defVal);
    };
    if (general.count(L"gcjfix")) g_gcjFix = getBool(L"gcjfix", g_gcjFix);
    if (general.count(L"showboundaries")) g_showBoundaries = getBool(L"showboundaries", g_showBoundaries);
    if (general.count(L"showlabels")) g_showLabels = getBool(L"showlabels", g_showLabels);
    if (general.count(L"alwayslabels")) g_alwaysLabels = getBool(L"alwayslabels", g_alwaysLabels);
    if (general.count(L"showlines")) g_showLines = getBool(L"showlines", g_showLines);
    if (general.count(L"showgrid")) g_grid = getBool(L"showgrid", g_grid);
    if (general.count(L"autoswitch")) g_autoSwitch = getBool(L"autoswitch", g_autoSwitch);
    if (general.count(L"tms")) g_tms = getBool(L"tms", g_tms);
    if (general.count(L"darkbackground")) g_darkBg = getBool(L"darkbackground", g_darkBg);
    if (general.count(L"measureunit")) g_measureUnit = _wtoi(general[L"measureunit"].c_str());

    for (auto& kv : layerPaths) {
        wstring v = kv.second;
        size_t bar = v.find(L'|');
        if (bar != wstring::npos) v = v.substr(0, bar);
        wstring path = ResolveConfigPath(v);
        AddTileLayer(path);
    }
    for (auto& kv : boundaryPaths) {
        wstring path = ResolveConfigPath(kv.second);
        LoadBoundaryPath(path, g_showBoundaries);
    }

    vector<int> zs = AvailableLevels();
    if (!zs.empty()) {
        int initialZ = zs.front();
        auto lit = general.find(L"level");
        if (lit != general.end()) {
            wstring lv = LowerW(TrimW(lit->second));
            if (lv != L"auto" && lv != L"min" && !lv.empty() && lv != L"max") {
                int want = _wtoi(lv.c_str());
                if (std::find(zs.begin(), zs.end(), want) != zs.end()) initialZ = want;
            } else if (lv == L"max") {
                initialZ = zs.back();
            }
        }
        g_curZ = initialZ;
        ResetView();
        RefreshZoomSlider();
    } else if (!g_points.empty() || !g_lines.empty() || !g_polys.empty()) {
        g_curZ = 15;
        FitToVectors();
        RefreshZoomSlider();
    }
    UpdateMenuChecks(g_hwnd);
    g_needRender = true;
    g_needOverlay = true;
    if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE);
}

// ================= 窗口过程 =================
LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        HMENU hMenu = CreateMenu();
        HMENU hFile = CreatePopupMenu();
        AppendMenuW(hFile, MF_STRING, ID_FILE_OPEN_TILES, L"打开/添加瓦片文件夹(&T)...");
        AppendMenuW(hFile, MF_STRING, ID_FILE_IMPORT_VEC, L"导入 KML/GPX(&I)...");
        AppendMenuW(hFile, MF_STRING, ID_FILE_IMPORT_BOUNDARY, L"导入边界线 KML(&B)...");
        AppendMenuW(hFile, MF_STRING, ID_FILE_SAVE, L"保存(&S)...");
        AppendMenuW(hFile, MF_SEPARATOR, 0, NULL);
        AppendMenuW(hFile, MF_STRING, ID_FILE_EXPORT_KML, L"导出 KML(&K)...");
        AppendMenuW(hFile, MF_STRING, ID_FILE_EXPORT_GPX, L"导出 GPX(&G)...");
        AppendMenuW(hFile, MF_STRING, ID_FILE_EXPORT_PNG, L"导出当前画面 PNG(&P)...");
        AppendMenuW(hFile, MF_STRING, ID_FILE_STITCH, L"框选区块拼接 PNG(&M)...");
        AppendMenuW(hFile, MF_SEPARATOR, 0, NULL);
        AppendMenuW(hFile, MF_STRING, ID_FILE_EXIT, L"退出(&X)");
        AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hFile, L"文件(&F)");

        HMENU hEdit = CreatePopupMenu();
        AppendMenuW(hEdit, MF_STRING, ID_EDIT_UNDO, L"撤销(&U)\tCtrl+Z");
        AppendMenuW(hEdit, MF_STRING, ID_EDIT_REDO, L"重做(&R)\tCtrl+Y");
        AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hEdit, L"编辑(&E)");

        HMENU hView = CreatePopupMenu();
        AppendMenuW(hView, MF_STRING, ID_VIEW_FIT, L"适合窗口(&F)");
        AppendMenuW(hView, MF_STRING, ID_VIEW_ZOOMIN, L"放大(&I)");
        AppendMenuW(hView, MF_STRING, ID_VIEW_ZOOMOUT, L"缩小(&O)");
        AppendMenuW(hView, MF_SEPARATOR, 0, NULL);
        AppendMenuW(hView, MF_STRING, ID_VIEW_AUTOSWITCH, L"滚轮自动切级(&A)");
        AppendMenuW(hView, MF_STRING, ID_VIEW_TMS, L"TMS 翻转(&T)");
        AppendMenuW(hView, MF_STRING, ID_VIEW_GRID, L"显示瓦片网格(&G)");
        AppendMenuW(hView, MF_STRING, ID_VIEW_LABELS, L"显示标签(&L)");
        AppendMenuW(hView, MF_STRING, ID_VIEW_BG, L"深色背景(&B)");
        g_hBoundaryMenu = CreatePopupMenu();
        AppendMenuW(hView, MF_POPUP, (UINT_PTR)g_hBoundaryMenu, L"边界线(&D)");
        AppendMenuW(hView, MF_STRING, ID_VIEW_GCJFIX, L"坐标纠偏 WGS84→GCJ-02(&C)");
        AppendMenuW(hView, MF_SEPARATOR, 0, NULL);
        AppendMenuW(hView, MF_STRING, ID_VIEW_LANDMARKS, L"地标列表/搜索(&L)...\tCtrl+L");
        AppendMenuW(hView, MF_STRING, ID_VIEW_FULLSCREEN, L"全屏(&F)\tF11");
        g_hBookmarkMenu = CreatePopupMenu();
        AppendMenuW(hView, MF_POPUP, (UINT_PTR)g_hBookmarkMenu, L"视图书签(&B)");
        AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hView, L"视图(&V)");

        HMENU hLabel = CreatePopupMenu();
        AppendMenuW(hLabel, MF_STRING, ID_LABEL_ADD, L"添加标签模式(&A)");
        AppendMenuW(hLabel, MF_STRING, ID_LABEL_CLEAR, L"清空标签(&C)");
        AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hLabel, L"标签(&L)");

        HMENU hTools = CreatePopupMenu();
        AppendMenuW(hTools, MF_STRING, ID_TOOL_MEASURE, L"测距(&M)");
        AppendMenuW(hTools, MF_STRING, ID_TOOL_AREA, L"面积测量(&A)");
        AppendMenuW(hTools, MF_STRING, ID_TOOL_MEASURE_CLEAR, L"清除测量(&C)");
        AppendMenuW(hTools, MF_STRING, ID_TOOL_MEASURE_COPY, L"复制测量结果(&P)\tCtrl+C");
        AppendMenuW(hTools, MF_SEPARATOR, 0, NULL);
        HMENU hUnit = CreatePopupMenu();
        AppendMenuW(hUnit, MF_STRING, ID_TOOL_UNIT_METRIC, L"公制自动 (m/km)");
        AppendMenuW(hUnit, MF_STRING, ID_TOOL_UNIT_KM, L"固定公里 (km)");
        AppendMenuW(hUnit, MF_STRING, ID_TOOL_UNIT_NMI, L"海里 (nm)");
        AppendMenuW(hTools, MF_POPUP, (UINT_PTR)hUnit, L"距离单位(&U)");
        AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hTools, L"工具(&T)");

        HMENU hHelp = CreatePopupMenu();
        AppendMenuW(hHelp, MF_STRING, ID_HELP_KEYS, L"快捷键说明(&K)\tF1");
        AppendMenuW(hHelp, MF_STRING, ID_HELP_ABOUT, L"关于(&A)");
        AppendMenuW(hMenu, MF_POPUP, (UINT_PTR)hHelp, L"帮助(&H)");

        SetMenu(hwnd, hMenu);
        DragAcceptFiles(hwnd, TRUE);
        UpdateMenuChecks(hwnd);

        g_ctrlFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH, L"Microsoft YaHei");
        g_boldFont = CreateFontW(-16, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH, L"Microsoft YaHei");
        RefreshZoomSlider();
        return 0;
    }
    case WM_SIZE: {
        g_clientW = LOWORD(lParam);
        g_clientH = HIWORD(lParam);
        g_needRender = true;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    case WM_APP_TILE_READY: {
        InterlockedExchange(&g_readyFlag, 0);
        g_needRender = true;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    case WM_APP_AUTOLOAD: {
        LoadConfigAndAutoOpen();
        return 0;
    }
    case WM_INITMENUPOPUP: {
        if ((HMENU)wParam == g_hBookmarkMenu) PopulateBookmarkMenu();
        if ((HMENU)wParam == g_hBoundaryMenu) PopulateBoundaryMenu(g_hBoundaryMenu);
        break;
    }
    case WM_DROPFILES: {
        ImportDroppedFiles(hwnd, (HDROP)wParam);
        return 0;
    }
    case WM_MOUSELEAVE: {
        g_mouseTracking = false;
        if (g_tbHover != 0) { g_tbHover = 0; InvalidateToolbar(hwnd); }
        if (g_mouseInMap) { g_mouseInMap = false; InvalidateStatus(hwnd); }
        return 0;
    }
    case WM_SETCURSOR: {
        if (LOWORD(lParam) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            if (pt.y < TOOLBAR_H) {
                SetCursor(LoadCursor(NULL, IDC_ARROW));
                return TRUE;
            }
            if (g_measureMode || g_areaMode || g_addMode || g_stitchSelectMode) {
                SetCursor(LoadCursor(NULL, IDC_CROSS));
                return TRUE;
            }
        }
        break;
    }
    case WM_CLOSE: {
        if (!g_points.empty() || !g_lines.empty() || !g_polys.empty()) {
            int r = MessageBoxW(hwnd, L"退出前是否保存地标/轨迹？", L"保存",
                MB_YESNOCANCEL | MB_ICONQUESTION);
            if (r == IDCANCEL) return 0;
            if (r == IDYES) {
                if (!SaveFeaturesInteractive(hwnd)) return 0;
            }
        }
        DestroyWindow(hwnd);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        if (g_needRender) {
            RenderToBackBuffer();
            g_needRender = false;
            g_needOverlay = false;
        } else if (g_needOverlay) {
            RenderOverlaysToBackBuffer();
            g_needOverlay = false;
        }
        if (g_backBuffer) {
            Graphics g(hdc);
            g.DrawImage(g_backBuffer, 0, 0, g_clientW, g_clientH);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        POINT pt;
        pt.x = GET_X_LPARAM(lParam);
        pt.y = GET_Y_LPARAM(lParam);
        ScreenToClient(hwnd, &pt);
        if (pt.y < TOOLBAR_H) return 0;
        double factor = pow(1.18, delta / 120.0);
        ZoomAt(pt.x, pt.y - TOOLBAR_H, factor);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
        if (y < TOOLBAR_H) {
            int hit = TbHitTest(x, y);
            if (hit == ID_SLIDER_Z) {
                g_tbSliderDrag = true;
                SetCapture(hwnd);
                SliderSetFromX(x);
                InvalidateToolbar(hwnd);
            } else if (hit != 0) {
                g_tbPressed = hit;
                InvalidateToolbar(hwnd);
            }
            return 0;
        }
        int mapHNow = g_clientH - TOOLBAR_H - STATUS_H;
        if (g_stitchSelectMode) {
            int my = y - TOOLBAR_H;
            if (my >= 0 && my < mapHNow) {
                g_stitchDragging = true;
                g_stitchX0 = g_stitchX1 = x;
                g_stitchY0 = g_stitchY1 = my;
                SetCapture(hwnd);
                g_needRender = true;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        if (g_measureMode || g_areaMode) {
            int my = y - TOOLBAR_H;
            if (my >= 0 && my < g_clientH - TOOLBAR_H - STATUS_H) {
                int node = FindMeasureNodeAt(x, my);
                if (node >= 0) {
                    g_dragNodeIdx = node;
                    SetCapture(hwnd);
                    return 0;
                }
            }
        }
        SetCapture(hwnd);
        g_dragging = true;
        g_downX = g_lastX = x;
        g_downY = g_lastY = y;
        g_movedDist = 0;
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
        if (y >= TOOLBAR_H && (g_measureMode || g_areaMode)) {
            int node = FindMeasureNodeAt(x, y - TOOLBAR_H);
            if (node > 0 && node < (int)g_measurePts.size() - 1) {
                g_measurePts.erase(g_measurePts.begin() + node);
                g_needRender = true;
                InvalidateRect(hwnd, NULL, FALSE);
                InvalidateStatus(hwnd);
            }
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
        if (g_tbSliderDrag) {
            SliderSetFromX(x);
            InvalidateToolbar(hwnd);
            return 0;
        }
        if (g_stitchDragging) {
            int mapH = g_clientH - TOOLBAR_H - STATUS_H;
            g_stitchX1 = x;
            g_stitchY1 = max(0, min(mapH - 1, y - TOOLBAR_H));
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g_dragNodeIdx >= 0) {
            int mapH = g_clientH - TOOLBAR_H - STATUS_H;
            int my = y - TOOLBAR_H;
            if (g_dragNodeIdx < (int)g_measurePts.size() && g_curZ >= 0) {
                double wx = g_camX + (x - g_clientW / 2.0) / g_scale;
                double wy = g_camY + (my - mapH / 2.0) / g_scale;
                double dlon, dlat, lon, lat;
                WorldToLonLat(g_curZ, wx, wy, dlon, dlat);
                FromDisplayLonLat(dlon, dlat, lon, lat);
                if (isfinite(lon) && isfinite(lat)) {
                    g_measurePts[g_dragNodeIdx] = {lon, lat};
                    g_needRender = true;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            return 0;
        }
        int mapH = g_clientH - TOOLBAR_H - STATUS_H;
        int my = y - TOOLBAR_H;
        bool inMap = (my >= 0 && my < mapH && y >= TOOLBAR_H);
        if (inMap && g_curZ >= 0) {
            double wx = g_camX + (x - g_clientW / 2.0) / g_scale;
            double wy = g_camY + (my - mapH / 2.0) / g_scale;
            double dlon, dlat;
            WorldToLonLat(g_curZ, wx, wy, dlon, dlat);
            FromDisplayLonLat(dlon, dlat, g_mouseLon, g_mouseLat);
            g_mouseInMap = true;
            if (!g_mouseTracking) {
                TRACKMOUSEEVENT tme = {};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
                g_mouseTracking = true;
            }
            InvalidateStatus(hwnd);
        } else if (g_mouseInMap) {
            g_mouseInMap = false;
            InvalidateStatus(hwnd);
        }
        if (!g_dragging) {
            int hit = TbHitTest(x, y);
            if (hit != g_tbHover) {
                g_tbHover = hit;
                InvalidateToolbar(hwnd);
            }
            if (y < TOOLBAR_H) return 0;
        }
        if (g_dragging) {
            int dx = x - g_lastX, dy = y - g_lastY;
            g_movedDist += abs(dx) + abs(dy);
            g_camX -= dx / g_scale;
            g_camY -= dy / g_scale;
            g_lastX = x; g_lastY = y;
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (g_tbSliderDrag) {
            g_tbSliderDrag = false;
            ReleaseCapture();
            InvalidateToolbar(hwnd);
            return 0;
        }
        if (g_tbPressed != 0) {
            int id = g_tbPressed;
            g_tbPressed = 0;
            InvalidateToolbar(hwnd);
            int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
            if (TbButtonContains(id, x, y)) {
                SendMessageW(hwnd, WM_COMMAND, (WPARAM)id, 0);
            }
            return 0;
        }
        if (g_stitchDragging) {
            int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
            int mapH = g_clientH - TOOLBAR_H - STATUS_H;
            g_stitchX1 = x;
            g_stitchY1 = max(0, min(mapH - 1, y - TOOLBAR_H));
            ReleaseCapture();
            if (abs(g_stitchX1 - g_stitchX0) >= 4 && abs(g_stitchY1 - g_stitchY0) >= 4)
                FinishStitchSelection(hwnd);
            else {
                g_stitchDragging = false;
                g_needRender = true;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        if (g_dragNodeIdx >= 0) {
            g_dragNodeIdx = -1;
            ReleaseCapture();
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g_dragging) {
            g_dragging = false;
            ReleaseCapture();
            int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
            if (g_movedDist < 5 && g_curZ >= 0) {
                int mapH = g_clientH - TOOLBAR_H - STATUS_H;
                int my = y - TOOLBAR_H;
                if (my < 0 || my >= mapH) return 0;
                if (g_measureMode || g_areaMode) {
                    double wx = g_camX + (x - g_clientW / 2.0) / g_scale;
                    double wy = g_camY + (my - mapH / 2.0) / g_scale;
                    double dlon, dlat, lon, lat;
                    WorldToLonLat(g_curZ, wx, wy, dlon, dlat);
                    FromDisplayLonLat(dlon, dlat, lon, lat);
                    if (isfinite(lon) && isfinite(lat)) {
                        g_measurePts.push_back({lon, lat});
                        g_needRender = true;
                        InvalidateRect(hwnd, NULL, FALSE);
                    }
                } else if (g_addMode) {
                    InputDlgData dd;
                    if (ShowInputDialog(hwnd, dd)) {
                        double wx = g_camX + (x - g_clientW / 2.0) / g_scale;
                        double wy = g_camY + (my - mapH / 2.0) / g_scale;
                        double dlon, dlat, lon, lat;
                        WorldToLonLat(g_curZ, wx, wy, dlon, dlat);
                        FromDisplayLonLat(dlon, dlat, lon, lat);
                        PushUndo();
                        AddPoint(lon, lat, dd.name, dd.desc, L"手动", true);
                        g_needRender = true;
                        InvalidateRect(hwnd, NULL, FALSE);
                    }
                } else {
                    int idx = FindPointAtScreen(x, my);
                    if (idx >= 0) {
                        InputDlgData dd;
                        dd.name = g_points[idx].name;
                        dd.desc = g_points[idx].desc;
                        if (ShowInputDialog(hwnd, dd)) {
                            PushUndo();
                            g_points[idx].name = dd.name;
                            g_points[idx].desc = dd.desc;
                            g_needRender = true;
                            InvalidateRect(hwnd, NULL, FALSE);
                        }
                    }
                }
            }
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
        int mapH = g_clientH - TOOLBAR_H - STATUS_H;
        int my = y - TOOLBAR_H;
        if (my < 0) return 0;
        if (g_stitchSelectMode) {
            g_stitchSelectMode = false;
            g_stitchDragging = false;
            ReleaseCapture();
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g_measureMode || g_areaMode) {
            g_measureMode = false;
            g_areaMode = false;
            g_dragNodeIdx = -1;
            UpdateMenuChecks(hwnd);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (my >= mapH || g_curZ < 0) return 0;
        g_ctxX = x;
        g_ctxY = my;
        g_ctxPointIdx = FindPointAtScreen(x, my);
        HMENU hCtx = CreatePopupMenu();
        if (g_ctxPointIdx >= 0) {
            AppendMenuW(hCtx, MF_STRING, ID_CTX_EDIT_LABEL, L"编辑地标(&E)");
            AppendMenuW(hCtx, MF_STRING, ID_CTX_DELETE_LABEL, L"删除地标(&D)");
        } else {
            AppendMenuW(hCtx, MF_STRING, ID_CTX_ADD_LABEL, L"在此添加地标(&A)");
        }
        POINT pt = {x, y};
        ClientToScreen(hwnd, &pt);
        int cmd = (int)TrackPopupMenu(hCtx, TPM_RETURNCMD | TPM_RIGHTBUTTON,
            pt.x, pt.y, 0, hwnd, NULL);
        DestroyMenu(hCtx);
        if (cmd == ID_CTX_ADD_LABEL) {
            InputDlgData dd;
            if (ShowInputDialog(hwnd, dd)) {
                double wx = g_camX + (g_ctxX - g_clientW / 2.0) / g_scale;
                double wy = g_camY + (g_ctxY - mapH / 2.0) / g_scale;
                double dlon, dlat, lon, lat;
                WorldToLonLat(g_curZ, wx, wy, dlon, dlat);
                FromDisplayLonLat(dlon, dlat, lon, lat);
                PushUndo();
                AddPoint(lon, lat, dd.name, dd.desc, L"手动", true);
                g_needRender = true;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        } else if (cmd == ID_CTX_EDIT_LABEL && g_ctxPointIdx >= 0 && g_ctxPointIdx < (int)g_points.size()) {
            InputDlgData dd;
            dd.name = g_points[g_ctxPointIdx].name;
            dd.desc = g_points[g_ctxPointIdx].desc;
            if (ShowInputDialog(hwnd, dd)) {
                PushUndo();
                g_points[g_ctxPointIdx].name = dd.name;
                g_points[g_ctxPointIdx].desc = dd.desc;
                g_needRender = true;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        } else if (cmd == ID_CTX_DELETE_LABEL && g_ctxPointIdx >= 0 && g_ctxPointIdx < (int)g_points.size()) {
            if (MessageBoxW(hwnd, L"删除这个地标？", L"确认", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                PushUndo();
                g_points.erase(g_points.begin() + g_ctxPointIdx);
                g_needRender = true;
                InvalidateRect(hwnd, NULL, FALSE);
            }
        }
        return 0;
    }
    case WM_KEYDOWN: {
        int vk = (int)wParam;
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        if (vk == VK_F11) { ToggleFullscreen(hwnd); return 0; }
        if (vk == VK_F1) { ShowShortcutHelp(hwnd); return 0; }
        if (ctrl) {
            if (vk == 'S') { SendMessageW(hwnd, WM_COMMAND, ID_FILE_SAVE, 0); return 0; }
            if (vk == 'Z') { SendMessageW(hwnd, WM_COMMAND, shift ? ID_EDIT_REDO : ID_EDIT_UNDO, 0); return 0; }
            if (vk == 'Y') { SendMessageW(hwnd, WM_COMMAND, ID_EDIT_REDO, 0); return 0; }
            if (vk == 'C') { SendMessageW(hwnd, WM_COMMAND, ID_TOOL_MEASURE_COPY, 0); return 0; }
            if (vk == 'B') { SendMessageW(hwnd, WM_COMMAND, ID_VIEW_BOOKMARK_ADD, 0); return 0; }
            if (vk == 'L') { SendMessageW(hwnd, WM_COMMAND, ID_VIEW_LANDMARKS, 0); return 0; }
        }
        if (vk == VK_ESCAPE && g_stitchSelectMode) {
            g_stitchSelectMode = false;
            g_stitchDragging = false;
            g_stitchSelValid = false;
            ReleaseCapture();
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if ((g_measureMode || g_areaMode) && vk == VK_BACK) {
            if (!g_measurePts.empty()) g_measurePts.pop_back();
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (vk == VK_ESCAPE && (g_measureMode || g_areaMode)) {
            g_measureMode = false;
            g_areaMode = false;
            g_measurePts.clear();
            UpdateMenuChecks(hwnd);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            return 0;
        }
        if (g_curZ < 0) break;
        double step = 80.0 / g_scale;
        if (vk == VK_LEFT) { g_camX -= step; g_needRender = true; InvalidateRect(hwnd, NULL, FALSE); }
        else if (vk == VK_RIGHT) { g_camX += step; g_needRender = true; InvalidateRect(hwnd, NULL, FALSE); }
        else if (vk == VK_UP) { g_camY -= step; g_needRender = true; InvalidateRect(hwnd, NULL, FALSE); }
        else if (vk == VK_DOWN) { g_camY += step; g_needRender = true; InvalidateRect(hwnd, NULL, FALSE); }
        else if (vk == VK_ADD || vk == VK_OEM_PLUS) ZoomAt(g_clientW / 2, (g_clientH - TOOLBAR_H - STATUS_H) / 2, 1.25);
        else if (vk == VK_SUBTRACT || vk == VK_OEM_MINUS) ZoomAt(g_clientW / 2, (g_clientH - TOOLBAR_H - STATUS_H) / 2, 0.8);
        else if (vk == 'R') { ResetView(); g_needRender = true; InvalidateRect(hwnd, NULL, FALSE); }
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        switch (id) {
        case ID_FILE_OPEN_TILES:
        case ID_BTN_ADD_LAYER:
            AddLayerInteractive(hwnd);
            break;
        case ID_BTN_LAYERS:
            ShowLayerMenu(hwnd);
            break;
        case ID_BTN_MORE:
            ShowMoreMenu(hwnd);
            break;
        case ID_FILE_IMPORT_BOUNDARY:
            ImportBoundaryFiles(hwnd);
            break;
        case ID_BTN_BOUNDARY:
            ShowBoundaryMenu(hwnd);
            break;
        case ID_BOUNDARY_SHOW_ALL:
            for (auto& bl : g_boundaries) bl.visible = true;
            UpdateMenuChecks(hwnd);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_BOUNDARY_HIDE_ALL:
            for (auto& bl : g_boundaries) bl.visible = false;
            UpdateMenuChecks(hwnd);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_BOUNDARY_CLEAR_ALL:
            g_boundaries.clear();
            UpdateMenuChecks(hwnd);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_VIEW_GCJFIX:
        case ID_BTN_GCJFIX:
            g_gcjFix = !g_gcjFix;
            UpdateMenuChecks(hwnd);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_FILE_IMPORT_VEC: {
            auto files = OpenVectorFiles(hwnd);
            int before = (int)(g_points.size() + g_lines.size() + g_polys.size());
            if (!files.empty()) PushUndo();
            for (auto& f : files) {
                vector<BYTE> bytes = ReadAllBytes(f);
                if (bytes.empty()) continue;
                wstring text = BytesToWString(bytes);
                wstring ext = GetExtLower(f);
                if (ext == L".kml") ParseKml(text);
                else if (ext == L".gpx") ParseGpx(text);
            }
            int after = (int)(g_points.size() + g_lines.size() + g_polys.size());
            if (after > before) {
                if (g_curZ < 0) { g_curZ = 15; FitToVectors(); }
                g_needRender = true;
                InvalidateRect(hwnd, NULL, FALSE);
            } else {
                if (!files.empty()) g_undoStack.pop_back();
                MessageBoxW(hwnd, L"没有导入到标签/轨迹", L"提示", MB_OK);
            }
            break;
        }
        case ID_FILE_EXPORT_KML: {
            if (g_points.empty() && g_lines.empty() && g_polys.empty()) { MessageBoxW(hwnd, L"没有标签可导出", L"提示", MB_OK); break; }
            wstring path = SaveFileDialog(hwnd, L"KML 文件\0*.kml\0", L"kml", L"离线标签.kml");
            if (!path.empty()) SaveTextFileUtf8(path, BuildKml());
            break;
        }
        case ID_FILE_EXPORT_GPX: {
            if (g_points.empty() && g_lines.empty() && g_polys.empty()) { MessageBoxW(hwnd, L"没有标签可导出", L"提示", MB_OK); break; }
            wstring path = SaveFileDialog(hwnd, L"GPX 文件\0*.gpx\0", L"gpx", L"离线标签.gpx");
            if (!path.empty()) SaveTextFileUtf8(path, BuildGpx());
            break;
        }
        case ID_FILE_EXPORT_PNG:
            ExportPng(hwnd);
            break;
        case ID_FILE_STITCH:
            ExportStitchPng(hwnd);
            break;
        case ID_FILE_SAVE:
        case ID_BTN_SAVE:
            SaveFeaturesInteractive(hwnd);
            break;
        case ID_FILE_EXIT:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            break;
        case ID_EDIT_UNDO:
            DoUndo();
            break;
        case ID_EDIT_REDO:
            DoRedo();
            break;
        case ID_VIEW_LANDMARKS:
            ShowLandmarkList(hwnd);
            break;
        case ID_VIEW_FULLSCREEN:
            ToggleFullscreen(hwnd);
            break;
        case ID_VIEW_BOOKMARK_ADD:
            AddBookmarkInteractive(hwnd);
            break;
        case ID_BOOKMARK_CLEAR:
            g_bookmarks.clear();
            break;
        case ID_HELP_KEYS:
            ShowShortcutHelp(hwnd);
            break;
        case ID_HELP_ABOUT:
            MessageBoxW(hwnd,
                L"离线瓦片地图查看器\n\n支持多图层瓦片叠加、地标/轨迹/面导入导出、测距与面积测量、\n多线程瓦片解码、选择性拼接导出 PNG。",
                L"关于", MB_OK | MB_ICONINFORMATION);
            break;
        case ID_VIEW_FIT:
            ResetView();
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_VIEW_ZOOMIN:
            ZoomAt(g_clientW / 2, (g_clientH - TOOLBAR_H - STATUS_H) / 2, 1.25);
            break;
        case ID_VIEW_ZOOMOUT:
            ZoomAt(g_clientW / 2, (g_clientH - TOOLBAR_H - STATUS_H) / 2, 0.8);
            break;
        case ID_VIEW_AUTOSWITCH:
            g_autoSwitch = !g_autoSwitch;
            UpdateMenuChecks(hwnd);
            break;
        case ID_VIEW_TMS:
            g_tms = !g_tms;
            UpdateMenuChecks(hwnd);
            ResetView();
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_VIEW_GRID:
            g_grid = !g_grid;
            UpdateMenuChecks(hwnd);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_VIEW_LABELS:
            g_showLabels = !g_showLabels;
            UpdateMenuChecks(hwnd);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_VIEW_BG:
            g_darkBg = !g_darkBg;
            UpdateMenuChecks(hwnd);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_LABEL_ADD:
            g_addMode = !g_addMode;
            if (g_addMode) { g_measureMode = false; g_areaMode = false; }
            UpdateMenuChecks(hwnd);
            SetCursor(LoadCursor(NULL, g_addMode ? IDC_CROSS : IDC_ARROW));
            break;
        case ID_TOOL_MEASURE:
        case ID_BTN_MEASURE:
            if (g_measureMode) {
                g_measureMode = false;
            } else {
                g_measureMode = true;
                g_areaMode = false;
                g_lastMeasureArea = false;
                g_measurePts.clear();
                g_addMode = false;
            }
            UpdateMenuChecks(hwnd);
            SetCursor(LoadCursor(NULL, g_measureMode ? IDC_CROSS : IDC_ARROW));
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_TOOL_AREA:
            if (g_areaMode) {
                g_areaMode = false;
            } else {
                g_areaMode = true;
                g_measureMode = false;
                g_lastMeasureArea = true;
                g_measurePts.clear();
                g_addMode = false;
            }
            UpdateMenuChecks(hwnd);
            SetCursor(LoadCursor(NULL, g_areaMode ? IDC_CROSS : IDC_ARROW));
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_TOOL_MEASURE_CLEAR:
            g_measurePts.clear();
            g_dragNodeIdx = -1;
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_TOOL_MEASURE_COPY: {
            if (g_measurePts.empty()) {
                MessageBoxW(hwnd, L"还没有测距/面积结果", L"提示", MB_OK);
                break;
            }
            if (CopyTextToClipboard(BuildMeasureText()))
                MessageBoxW(hwnd, L"测量结果已复制到剪贴板", L"提示", MB_OK);
            break;
        }
        case ID_TOOL_UNIT_METRIC:
        case ID_TOOL_UNIT_KM:
        case ID_TOOL_UNIT_NMI:
            g_measureUnit = (id == ID_TOOL_UNIT_METRIC) ? 0 : (id == ID_TOOL_UNIT_KM ? 1 : 2);
            UpdateMenuChecks(hwnd);
            g_needRender = true;
            InvalidateRect(hwnd, NULL, FALSE);
            break;
        case ID_LABEL_CLEAR: {
            if (g_points.empty() && g_lines.empty() && g_polys.empty()) break;
            if (MessageBoxW(hwnd, L"确定清空所有标签/轨迹？", L"确认", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                PushUndo();
                g_points.clear(); g_lines.clear(); g_polys.clear();
                g_needRender = true;
                InvalidateRect(hwnd, NULL, FALSE);
            }
            break;
        }
        default:
            if (id >= ID_BOOKMARK_FIRST && id <= ID_BOOKMARK_LAST) {
                GotoBookmark(hwnd, id - ID_BOOKMARK_FIRST);
            } else if (id >= ID_BOUNDARY_TOGGLE_BASE && id < ID_BOUNDARY_TOGGLE_BASE + 90) {
                int idx = id - ID_BOUNDARY_TOGGLE_BASE;
                if (idx >= 0 && idx < (int)g_boundaries.size()) {
                    g_boundaries[idx].visible = !g_boundaries[idx].visible;
                    UpdateMenuChecks(hwnd);
                    g_needRender = true;
                    InvalidateRect(hwnd, NULL, FALSE);
                }
            }
            break;
        }
        return 0;
    }
    case WM_DESTROY: {
        StopWorkers();
        ClearCache();
        delete g_backBuffer;
        g_backBuffer = nullptr;
        if (g_ctrlFont) { DeleteObject(g_ctrlFont); g_ctrlFont = nullptr; }
        if (g_boldFont) { DeleteObject(g_boldFont); g_boldFont = nullptr; }
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ================= 入口 =================
int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nShow) {
    g_hInst = hInst;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    InitCommonControls();

    GdiplusStartupInput gsi;
    ULONG_PTR token = 0;
    GdiplusStartup(&token, &gsi, NULL);
    StartWorkers();

    HICON hIconBig = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR);
    HICON hIconSmall = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = NULL;
    wc.lpszClassName = L"MapViewerWnd";
    wc.hIcon = hIconBig;
    wc.hIconSm = hIconSmall;
    RegisterClassExW(&wc);

    g_hwnd = CreateWindowExW(0, L"MapViewerWnd", L"离线瓦片地图",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1200, 800,
        NULL, NULL, hInst, NULL);
    if (!g_hwnd) return 1;
    SendMessageW(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)hIconBig);
    SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hIconSmall);

    ShowWindow(g_hwnd, nShow);
    UpdateWindow(g_hwnd);
    SetFocus(g_hwnd);
    PostMessageW(g_hwnd, WM_APP_AUTOLOAD, 0, 0);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(token);
    CoUninitialize();
    return 0;
}
