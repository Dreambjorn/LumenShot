#pragma once
#include "image/color.hpp"
#include "ui/window_snap.hpp"
#include "ui/magnifier.hpp"
#include "ui/selection_toolbars.hpp"
#include "image/privacy.hpp"
#include "image/annotation_compositor.hpp"
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace hdrshot {

enum class MarkTool { Select, Pen, Line, Arrow, Rectangle, Marker, Text, Redact, Blur, Pixelate };
struct Annotation {
    MarkTool tool = MarkTool::Pen;
    COLORREF color = RGB(255,0,0);
    std::vector<POINT> points;
    std::wstring text;
};
enum class SelectionAction { Cancel, Save, Copy };
struct SelectionResult {
    SelectionAction action = SelectionAction::Cancel;
    RECT rect{};
    std::vector<Annotation> marks;
};
inline RECT normalize_rect(POINT a, POINT b) {
    return {std::min(a.x,b.x),std::min(a.y,b.y),std::max(a.x,b.x),std::max(a.y,b.y)};
}
inline bool valid_rect(RECT r) { return r.right>r.left && r.bottom>r.top; }
inline RECT tooltip_rect(RECT area,RECT button,SIZE size,bool vertical) {
    if(!valid_rect(area) || size.cx<=0 || size.cy<=0) return {};
    const LONG margin=std::min({4l,(area.right-area.left-1)/2,(area.bottom-area.top-1)/2});
    const LONG width=std::min(size.cx,area.right-area.left-2*margin),height=std::min(size.cy,area.bottom-area.top-2*margin);
    LONG x=vertical?button.right+8:(button.left+button.right-width)/2;
    LONG y=vertical?(button.top+button.bottom-height)/2:button.bottom+8;
    if(vertical && x+width>area.right-margin) x=button.left-8-width;
    if(!vertical && y+height>area.bottom-margin) y=button.top-8-height;
    x=std::clamp(x,area.left+margin,area.right-margin-width);
    y=std::clamp(y,area.top+margin,area.bottom-margin-height);
    return {x,y,x+width,y+height};
}
inline Frame crop_frame(const Frame& source,RECT rect) {
    if (!valid_rect(rect) || rect.left<0 || rect.top<0
        || rect.right>LONG(source.width) || rect.bottom>LONG(source.height))
        throw std::runtime_error("Selection is outside the captured image.");
    Frame result;
    result.width=unsigned(rect.right-rect.left);result.height=unsigned(rect.bottom-rect.top);
    result.hdr=source.hdr;result.sdr_white=source.sdr_white;result.backend=source.backend;
    if(!source.regions.empty()) {
        result.hdr=false;result.sdr_white=80;
        for(const auto& region:source.regions) {
            const LONG left=std::max(rect.left,LONG(region.x)),top=std::max(rect.top,LONG(region.y));
            const LONG right=std::min(rect.right,LONG(region.x+region.width));
            const LONG bottom=std::min(rect.bottom,LONG(region.y+region.height));
            if(right<=left || bottom<=top) continue;
            result.regions.push_back({unsigned(left-rect.left),unsigned(top-rect.top),unsigned(right-left),
                                      unsigned(bottom-top),region.hdr,region.sdr_white});
            result.hdr=result.hdr || region.hdr;
        }
    }
    // An all-SDR capture has no float pixels; HDR consumers reject the empty crop.
    if(source.pixels.empty()) return result;
    result.pixels.resize(checked_pixels(result.width,result.height));
    for(unsigned y=0;y<result.height;++y)
        std::copy_n(source.pixels.begin()+std::size_t(y+rect.top)*source.width+rect.left,
                    result.width,result.pixels.begin()+std::size_t(y)*result.width);
    return result;
}
inline Image crop_image(const Image& source,RECT rect) {
    if(!valid_rect(rect) || rect.left<0 || rect.top<0
       || rect.right>LONG(source.width) || rect.bottom>LONG(source.height))
        throw std::runtime_error("Selection is outside the converted image.");
    Image result;
    result.width=unsigned(rect.right-rect.left);result.height=unsigned(rect.bottom-rect.top);
    result.tone_mapped=source.tone_mapped;result.source_peak=source.source_peak;
    result.reference_white=source.reference_white;result.description=source.description;
    result.bgra.resize(checked_pixels(result.width,result.height)*4);
    for(unsigned y=0;y<result.height;++y)
        std::memcpy(result.bgra.data()+std::size_t(y)*result.width*4,
            source.bgra.data()+(std::size_t(y+rect.top)*source.width+rect.left)*4,result.width*4);
    return result;
}
inline bool privacy_tool(MarkTool tool) {return tool>=MarkTool::Redact && tool<=MarkTool::Pixelate;}
inline RECT privacy_rect(const Annotation& mark,POINT offset={},double scale_x=1,double scale_y=1) {
    if(mark.points.empty()) return {};
    const RECT rect=normalize_rect(mark.points.front(),mark.points.back());
    // Cover whole source pixels even when a crop is scaled by a fractional factor.
    return {LONG(std::floor((rect.left-offset.x)*scale_x)),LONG(std::floor((rect.top-offset.y)*scale_y)),
            LONG(std::ceil((double(rect.right)-offset.x+1)*scale_x)),LONG(std::ceil((double(rect.bottom)-offset.y+1)*scale_y))};
}
inline PrivacyEffect privacy_effect(MarkTool tool) {return static_cast<PrivacyEffect>(int(tool)-int(MarkTool::Redact));}
inline unsigned privacy_amount(MarkTool tool,double scale_x=1,double scale_y=1) {
    return unsigned(std::max(1l,std::lround((tool==MarkTool::Blur?8:12)*(scale_x+scale_y)*.5)));
}
template<class Pixels>
void apply_privacy_marks(Pixels& pixels,const std::vector<Annotation>& marks,POINT offset={},
                         double scale_x=1,double scale_y=1,bool redact_only=false) {
    for(const auto& mark:marks) if(privacy_tool(mark.tool) && (!redact_only || mark.tool==MarkTool::Redact))
        apply_privacy(pixels,privacy_rect(mark,offset,scale_x,scale_y),privacy_effect(mark.tool),privacy_amount(mark.tool,scale_x,scale_y));
}
inline void draw_privacy(HDC dc,const Annotation& mark,POINT offset,double scale_x,double scale_y) {
    RECT clip{},rect{};
    if(GetClipBox(dc,&clip)==ERROR) throw std::runtime_error("Cannot read privacy drawing bounds.");
    const auto requested=privacy_rect(mark,offset,scale_x,scale_y);
    if(!IntersectRect(&rect,&clip,&requested)) return;
    if(mark.tool==MarkTool::Redact) {
        if(!FillRect(dc,&rect,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)))) throw std::runtime_error("Cannot draw opaque redaction.");
        return;
    }
    const unsigned width=unsigned(rect.right-rect.left),height=unsigned(rect.bottom-rect.top);
    BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=LONG(width);info.bmiHeader.biHeight=-LONG(height);info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;
    void* pixels=nullptr;HDC memory=CreateCompatibleDC(dc);
    HBITMAP bitmap=memory?CreateDIBSection(memory,&info,DIB_RGB_COLORS,&pixels,nullptr,0):nullptr;
    if(!bitmap) {if(memory) DeleteDC(memory);throw std::runtime_error("Cannot draw privacy effect.");}
    HGDIOBJ old=SelectObject(memory,bitmap);
    struct Release {HDC dc;HBITMAP bitmap;HGDIOBJ old;~Release(){SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);}} release{memory,bitmap,old};
    if(!BitBlt(memory,0,0,int(width),int(height),dc,rect.left,rect.top,SRCCOPY)) throw std::runtime_error("Cannot read privacy effect pixels.");
    GdiFlush();
    privacy_bgra(static_cast<std::uint8_t*>(pixels),width,height,{0,0,LONG(width),LONG(height)},
                 privacy_effect(mark.tool),privacy_amount(mark.tool,scale_x,scale_y));
    if(!BitBlt(dc,rect.left,rect.top,int(width),int(height),memory,0,0,SRCCOPY)) throw std::runtime_error("Cannot draw privacy effect pixels.");
}
inline void draw_annotation(HDC dc,const Annotation& mark,POINT offset={},double scale_x=1,double scale_y=1) {
    if(mark.points.empty()) return;
    if(privacy_tool(mark.tool)) {draw_privacy(dc,mark,offset,scale_x,scale_y);return;}
    const auto point=[&](std::size_t i) {
        return POINT{LONG(std::lround((mark.points[i].x-offset.x)*scale_x)),LONG(std::lround((mark.points[i].y-offset.y)*scale_y))};
    };
    const double scale=(scale_x+scale_y)*.5;
    const int width=std::max(1,int(std::lround((mark.tool==MarkTool::Marker?14:3)*scale)));
    HPEN pen=CreatePen(PS_SOLID,width,mark.color);
    HGDIOBJ old_pen=SelectObject(dc,pen),old_brush=SelectObject(dc,GetStockObject(HOLLOW_BRUSH));
    const POINT a=point(0),b=point(mark.points.size()-1);
    if(mark.tool==MarkTool::Text) {
        HFONT font=CreateFontW(-std::max(1,int(std::lround(23*scale_y))),0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        HGDIOBJ old_font=SelectObject(dc,font);
        SetTextColor(dc,mark.color);SetBkMode(dc,TRANSPARENT);
        TextOutW(dc,a.x,a.y,mark.text.c_str(),int(mark.text.size()));
        SelectObject(dc,old_font);DeleteObject(font);
    } else if(mark.tool==MarkTool::Rectangle) {
        Rectangle(dc,std::min(a.x,b.x),std::min(a.y,b.y),std::max(a.x,b.x)+1,std::max(a.y,b.y)+1);
    } else {
        MoveToEx(dc,a.x,a.y,nullptr);
        if(mark.points.size()==1) LineTo(dc,a.x+1,a.y+1);
        for(std::size_t i=1;i<mark.points.size();++i) {const POINT p=point(i);LineTo(dc,p.x,p.y);}
        if(mark.tool==MarkTool::Arrow) {
            const double angle=std::atan2(double(b.y-a.y),double(b.x-a.x));
            const POINT head[3]={{b.x-LONG(15*scale*std::cos(angle-.45)),b.y-LONG(15*scale*std::sin(angle-.45))},
                                 b,{b.x-LONG(15*scale*std::cos(angle+.45)),b.y-LONG(15*scale*std::sin(angle+.45))}};
            Polyline(dc,head,3);
        }
    }
    SelectObject(dc,old_brush);SelectObject(dc,old_pen);DeleteObject(pen);
}
inline void annotate(Image& image,const std::vector<Annotation>& marks,POINT offset,double scale_x=1,double scale_y=1) {
    DiagnosticTimer timing(DiagnosticStage::Annotation);
    if(marks.empty()) return;
    BITMAPINFO info{};
    info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth=LONG(image.width);info.bmiHeader.biHeight=-LONG(image.height);
    info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
    void* data=nullptr;
    HDC dc=CreateCompatibleDC(nullptr);
    HBITMAP bitmap=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&data,nullptr,0);
    if(!dc || !bitmap) {if(dc) DeleteDC(dc);throw std::runtime_error("Cannot draw screenshot annotations.");}
    HGDIOBJ old=SelectObject(dc,bitmap);
    std::memcpy(data,image.bgra.data(),image.bgra.size());
    for(const auto& mark:marks) draw_annotation(dc,mark,offset,scale_x,scale_y);
    GdiFlush();
    std::memcpy(image.bgra.data(),data,image.bgra.size());
    for(std::size_t i=3;i<image.bgra.size();i+=4) image.bgra[i]=255;
    SelectObject(dc,old);DeleteObject(bitmap);DeleteDC(dc);
}
inline void annotate_hdr(Frame& frame,const std::vector<Annotation>& marks,POINT offset={},
                         double scale_x=1,double scale_y=1,double paper_white=0) {
    DiagnosticTimer timing(DiagnosticStage::Annotation);
    if(marks.empty()) return;
    Image coverage;coverage.width=frame.width;coverage.height=frame.height;
    coverage.bgra.resize(checked_pixels(frame.width,frame.height)*4);
    for(const auto& mark:marks) {
        if(privacy_tool(mark.tool)) {apply_privacy_marks(frame,{mark},offset,scale_x,scale_y);continue;}
        // GDI discards alpha, so a white silhouette provides independent stroke coverage.
        std::fill(coverage.bgra.begin(),coverage.bgra.end(),0);
        auto silhouette=mark;silhouette.color=RGB(255,255,255);
        annotate(coverage,{silhouette},offset,scale_x,scale_y);
        const auto& lookup=srgb_lookup();
        composite_annotation(frame,coverage,{lookup[GetRValue(mark.color)],lookup[GetGValue(mark.color)],
                                             lookup[GetBValue(mark.color)]},paper_white);
    }
}
inline std::vector<std::uint8_t> clipboard_dib(const Image& image) {
    const auto bytes=checked_pixels(image.width,image.height)*4;
    if(image.bgra.size()!=bytes) throw std::runtime_error("Invalid clipboard pixels.");
    BITMAPV5HEADER header{};
    header.bV5Size=sizeof(header);header.bV5Width=LONG(image.width);header.bV5Height=-LONG(image.height);
    header.bV5Planes=1;header.bV5BitCount=32;header.bV5Compression=BI_BITFIELDS;
    header.bV5SizeImage=DWORD(bytes);header.bV5RedMask=0x00ff0000;header.bV5GreenMask=0x0000ff00;
    header.bV5BlueMask=0x000000ff;header.bV5AlphaMask=0xff000000;
    header.bV5CSType=0x73524742;header.bV5Intent=LCS_GM_IMAGES;
    std::vector<std::uint8_t> data(sizeof(header)+bytes);
    std::memcpy(data.data(),&header,sizeof(header));
    std::memcpy(data.data()+sizeof(header),image.bgra.data(),bytes);
    return data;
}
inline std::vector<std::uint8_t> clipboard_file(const std::filesystem::path& path) {
    const auto name=path.wstring();
    if(!path.is_absolute() || name.find(L'\0')!=std::wstring::npos || !std::filesystem::is_regular_file(path))
        throw std::runtime_error("The saved HDR clipboard file is unavailable.");
    DROPFILES header{};header.pFiles=sizeof(header);header.fWide=TRUE;
    std::vector<std::uint8_t> data(sizeof(header)+(name.size()+2)*sizeof(wchar_t));
    std::memcpy(data.data(),&header,sizeof(header));
    std::memcpy(data.data()+sizeof(header),name.data(),name.size()*sizeof(wchar_t));
    return data;
}
struct ClipboardBlocks {
    HGLOBAL image=nullptr,file=nullptr,effect=nullptr;
    UINT effect_format=0;
    ClipboardBlocks()=default;
    ClipboardBlocks(const ClipboardBlocks&)=delete;
    ClipboardBlocks& operator=(const ClipboardBlocks&)=delete;
    ~ClipboardBlocks(){if(image) GlobalFree(image);if(file) GlobalFree(file);if(effect) GlobalFree(effect);}
    static HGLOBAL allocate(const std::vector<std::uint8_t>& data) {
        HGLOBAL block=GlobalAlloc(GMEM_MOVEABLE,data.size());
        if(!block) throw std::runtime_error("Cannot allocate clipboard image.");
        void* memory=GlobalLock(block);
        if(!memory) {GlobalFree(block);throw std::runtime_error("Cannot access clipboard image.");}
        std::memcpy(memory,data.data(),data.size());GlobalUnlock(block);return block;
    }
    void prepare_file(const std::filesystem::path& path) {
        if(path.empty()) return;
        try {
            const auto data=clipboard_file(path);
            effect_format=RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
            if(!effect_format) throw std::runtime_error("Cannot register clipboard file copying.");
            const DWORD copying=DROPEFFECT_COPY;
            std::vector<std::uint8_t> preference(sizeof(copying));std::memcpy(preference.data(),&copying,sizeof(copying));
            effect=allocate(preference);file=allocate(data);
        } catch(const std::exception&) {}
    }
    // Published blocks belong to Windows and must not be freed here.
    void publish_image() {
        if(!image) return;
        if(!SetClipboardData(CF_DIBV5,image)) throw std::runtime_error("Cannot copy screenshot to clipboard.");
        image=nullptr;
    }
    bool publish_file() {
        if(!SetClipboardData(effect_format,effect)) return false;
        effect=nullptr;
        if(!SetClipboardData(CF_HDROP,file)) return false;
        file=nullptr;return true;
    }
};
// Clipboard history, sync and remote-desktop tools can hold it well past 200 ms.
inline constexpr ULONGLONG clipboard_wait_ms=2000;
class ClipboardSession {
public:
    explicit ClipboardSession(HWND owner) {
        const auto deadline=GetTickCount64()+clipboard_wait_ms;
        while(!OpenClipboard(owner)) {
            if(GetTickCount64()>=deadline) throw std::runtime_error("Clipboard is busy. Try copying again.");
            Sleep(15);
        }
    }
    ~ClipboardSession(){CloseClipboard();}
    ClipboardSession(const ClipboardSession&)=delete;
    ClipboardSession& operator=(const ClipboardSession&)=delete;
};
inline bool copy_image(HWND owner,const Image& image,const std::filesystem::path& hdr_file={},bool hdr_only=false) {
    DiagnosticTimer timing(DiagnosticStage::Clipboard);
    ClipboardBlocks blocks;
    blocks.image=ClipboardBlocks::allocate(clipboard_dib(image));blocks.prepare_file(hdr_file);
    ClipboardSession session(owner);
    if(!EmptyClipboard()) throw std::runtime_error("Cannot copy screenshot to clipboard.");
    if(!hdr_only || !blocks.file) blocks.publish_image();
    if(!blocks.file) return false;
    // Keep the prepared SDR handle until both HDR publications succeed.
    if(!blocks.publish_file()) {blocks.publish_image();return false;}
    return true;
}
enum class ClipboardAppend { Added, Failed, Replaced };
// Adds the finished HDR file beside the SDR image unless something newer was copied meanwhile.
inline ClipboardAppend append_clipboard_file(HWND owner,const std::filesystem::path& hdr_file) {
    DiagnosticTimer timing(DiagnosticStage::Clipboard);
    ClipboardBlocks blocks;blocks.prepare_file(hdr_file);
    try {
        ClipboardSession session(owner);
        if(GetClipboardOwner()!=owner) return ClipboardAppend::Replaced;
        return blocks.file && blocks.publish_file()?ClipboardAppend::Added:ClipboardAppend::Failed;
    } catch(const std::exception&) {return ClipboardAppend::Failed;}
}

inline constexpr int selection_escape_hotkey_id=1;
struct SelectionShortcut {int id;UINT key;};
inline constexpr SelectionShortcut selection_shortcuts[]={{2,'A'},{3,'C'},{4,'S'}};

class SelectionSurface {
    HDC dc_=nullptr;
    HBITMAP bitmap_=nullptr;
    HGDIOBJ previous_=nullptr;
    void* pixels_=nullptr;
    void clear() noexcept {
        if(previous_ && previous_!=HGDI_ERROR) SelectObject(dc_,previous_);
        if(bitmap_) DeleteObject(bitmap_);
        if(dc_) DeleteDC(dc_);
        dc_=nullptr;bitmap_=nullptr;previous_=nullptr;pixels_=nullptr;
    }
public:
    SelectionSurface()=default;
    SelectionSurface(const SelectionSurface&)=delete;
    SelectionSurface& operator=(const SelectionSurface&)=delete;
    ~SelectionSurface(){clear();}
    void create(HDC target,unsigned width,unsigned height) {
        if(dc_) return;
        BITMAPINFO info{};info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);
        info.bmiHeader.biWidth=LONG(width);info.bmiHeader.biHeight=-LONG(height);
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        dc_=CreateCompatibleDC(target);
        if(dc_) bitmap_=CreateDIBSection(target,&info,DIB_RGB_COLORS,&pixels_,nullptr,0);
        if(bitmap_) previous_=SelectObject(dc_,bitmap_);
        if(!dc_ || !bitmap_ || !previous_ || previous_==HGDI_ERROR) {
            clear();throw std::runtime_error("Cannot allocate selection drawing surface.");
        }
    }
    HDC dc() const {return dc_;}
    std::uint8_t* pixels() const {return static_cast<std::uint8_t*>(pixels_);}
};

class RegionSelector {
    static constexpr wchar_t class_name[]=L"LumenShotRegionSelector";
    HWND window_=nullptr,edit_=nullptr;
    Image image_;
    SelectionSurface original_,dimmed_,buffer_,edited_;
    bool edited_dirty_=true;
    static constexpr int vertical_buttons=11,toolbar_buttons=14;
    RECT last_visual_{};
    RECT selection_{},drag_start_{},snap_hover_{},snap_pending_{};
    std::vector<RECT> snap_windows_;
    POINT anchor_{},text_origin_{},pointer_{};
    RECT magnifier_{};
    int magnifier_cell_=8;
    bool pointer_inside_=false,magnifier_enabled_=false,window_snapping_=false;
    std::wstring magnifier_label_;
    std::vector<Annotation> marks_,replaced_marks_;
    Annotation current_;
    MarkTool tool_=MarkTool::Select,replaced_tool_=MarkTool::Select;
    COLORREF color_=RGB(255,0,0);
    HFONT font_=nullptr;
    SelectionAction action_=SelectionAction::Cancel;
    int drag_=0,resize_=0,hover_=-1;
    bool quick_copy_=false,finished_=false,shortcuts_registered_=false,notice_=false;
    RECT vertical_{},horizontal_{},hint_bounds_{};
    std::wstring hint_;

    POINT clamp_point(POINT p) const {
        return {std::clamp(p.x,0l,LONG(image_.width)),std::clamp(p.y,0l,LONG(image_.height))};
    }
    void layout() {
        if(notice_ && valid_rect(selection_)) {notice_=false;hint_.clear();}
        RECT area{0,0,LONG(image_.width),LONG(image_.height)};
        if(window_) {
            POINT origin{};ClientToScreen(window_,&origin);
            const POINT target=notice_?pointer_:POINT{selection_.right-1,selection_.bottom-1};
            const POINT corner{origin.x+target.x,origin.y+target.y};
            MONITORINFO monitor{};monitor.cbSize=sizeof(monitor);
            if(GetMonitorInfoW(MonitorFromPoint(corner,MONITOR_DEFAULTTONEAREST),&monitor)) {
                OffsetRect(&monitor.rcMonitor,-origin.x,-origin.y);RECT visible{};
                if(IntersectRect(&visible,&area,&monitor.rcMonitor)) area=visible;
            }
        }
        // A virtual desktop can contain gaps where no toolbar is visible.
        const auto bars=selection_toolbars(area,selection_);
        vertical_=bars.first;horizontal_=bars.second;
        hint_bounds_={};
        if(!hint_.empty() && (hover_>=0 || notice_)) {
            HDC dc=GetDC(window_);
            if(!dc) throw std::runtime_error("Cannot measure selection tooltip.");
            HGDIOBJ old=SelectObject(dc,font_);SIZE size{};
            const BOOL measured=GetTextExtentPoint32W(dc,hint_.c_str(),int(hint_.size()),&size);
            SelectObject(dc,old);ReleaseDC(window_,dc);
            if(!measured) throw std::runtime_error("Cannot measure selection tooltip.");
            const RECT near_pointer{pointer_.x-12,pointer_.y-12,pointer_.x+12,pointer_.y+12};
            hint_bounds_=tooltip_rect(area,notice_?near_pointer:button_bounds(hover_),{size.cx+16,size.cy+10},
                                      !notice_ && (hover_<8 || hover_>=11));
        }
    }
    bool update_pointer(POINT point) {
        const bool inside=(point.x>=0 && point.y>=0 && point.x<LONG(image_.width) && point.y<LONG(image_.height)) || drag_;
        const POINT next{std::clamp(point.x,0l,LONG(image_.width)-1),std::clamp(point.y,0l,LONG(image_.height)-1)};
        const bool changed=inside!=pointer_inside_ || next.x!=pointer_.x || next.y!=pointer_.y;
        if(inside && !pointer_inside_ && window_) {
            TRACKMOUSEEVENT tracking{sizeof(tracking),TME_LEAVE,window_,0};TrackMouseEvent(&tracking);
        }
        pointer_=next;pointer_inside_=inside;return changed;
    }
    void layout_magnifier() {
        magnifier_={};magnifier_label_.clear();
        if(!magnifier_enabled_ || !pointer_inside_ || edit_ || tool_!=MarkTool::Select || hover_>=0 || drag_==4) return;
        RECT area{0,0,LONG(image_.width),LONG(image_.height)};
        if(window_) {
            POINT origin{};ClientToScreen(window_,&origin);
            MONITORINFO monitor{};monitor.cbSize=sizeof(monitor);
            if(GetMonitorInfoW(MonitorFromPoint({origin.x+pointer_.x,origin.y+pointer_.y},MONITOR_DEFAULTTONEAREST),&monitor)) {
                OffsetRect(&monitor.rcMonitor,-origin.x,-origin.y);RECT visible{};
                if(!IntersectRect(&visible,&area,&monitor.rcMonitor)) return;
                area=visible;
            }
        }
        const UINT dpi=window_?GetDpiForWindow(window_):96;
        magnifier_cell_=std::clamp(MulDiv(8,dpi?dpi:96,96),6,24);
        const RECT dimensions=valid_rect(selection_)?selection_:snap_hover_;
        if(valid_rect(dimensions)) magnifier_label_=std::to_wstring(dimensions.right-dimensions.left)+L" x "+std::to_wstring(dimensions.bottom-dimensions.top);
        const LONG grid=11*magnifier_cell_;
        const SIZE size{std::max(grid+12,magnifier_label_.empty()?0l:144l),grid+(magnifier_label_.empty()?12:38)};
        magnifier_=magnifier_rect(area,pointer_,size);
    }
    void invalidate_magnifier() {
        if(!window_ || finished_) return;
        const RECT previous=magnifier_;layout_magnifier();
        if(valid_rect(previous)) InvalidateRect(window_,&previous,FALSE);
        if(valid_rect(magnifier_)) InvalidateRect(window_,&magnifier_,FALSE);
        last_visual_=visual_bounds();
    }
    RECT button_bounds(int index) const {
        if(index<8 || index>=11) {
            const int slot=selection_tool_slot(index);
            return {vertical_.left+3,vertical_.top+4+slot*32,vertical_.right-3,vertical_.top+4+(slot+1)*32};
        }
        const int i=index-8;
        return {horizontal_.left+4+i*42,horizontal_.top+3,horizontal_.left+4+(i+1)*42,horizontal_.bottom-3};
    }
    int hit_button(POINT p) const {
        if(!valid_rect(selection_)) return -1;
        if(PtInRect(&vertical_,p)) {
            const int slot=std::clamp(int((p.y-vertical_.top-4)/32),0,vertical_buttons-1);return selection_tool_order[slot];
        }
        if(PtInRect(&horizontal_,p)) return 8+std::clamp(int((p.x-horizontal_.left-4)/42),0,2);
        return -1;
    }
    int hit_handle(POINT p) const {
        if(!valid_rect(selection_)) return 0;
        int bits=0;
        if(std::abs(p.x-selection_.left)<=7) bits|=1;
        if(std::abs(p.x-selection_.right)<=7) bits|=2;
        if(std::abs(p.y-selection_.top)<=7) bits|=4;
        if(std::abs(p.y-selection_.bottom)<=7) bits|=8;
        if(p.x<selection_.left-7 || p.x>selection_.right+7
           || p.y<selection_.top-7 || p.y>selection_.bottom+7) return 0;
        return bits;
    }
    RECT visual_bounds() const {
        RECT bounds{};
        const auto include=[&](RECT rect) {RECT combined{};UnionRect(&combined,&bounds,&rect);bounds=combined;};
        if(valid_rect(selection_)) {
            RECT selection=selection_;InflateRect(&selection,5,5);
            selection.top=std::min(selection.top,std::max(0l,selection_.top-25));
            selection.right=std::max(selection.right,selection_.left+220);
            include(selection);
            if(!drag_) {include(vertical_);include(horizontal_);}
        }
        if(valid_rect(snap_hover_)) {RECT hover=snap_hover_;InflateRect(&hover,2,2);include(hover);}
        if(valid_rect(magnifier_)) include(magnifier_);
        if(!hint_.empty()) include(hint_bounds_);
        return bounds;
    }
    void invalidate() {
        if(!window_ || finished_) return;
        edited_dirty_=true;
        const RECT previous=last_visual_;
        if(!drag_) layout();
        layout_magnifier();
        last_visual_=visual_bounds();
        if(valid_rect(previous)) InvalidateRect(window_,&previous,FALSE);
        if(valid_rect(last_visual_)) InvalidateRect(window_,&last_visual_,FALSE);
    }
    void finish(SelectionAction action) {
        if(finished_) return;
        if(action==SelectionAction::Cancel) {
            const HWND popup=GetLastActivePopup(window_);
            if(popup && popup!=window_) SendMessageW(popup,WM_CLOSE,0,0);
        }
        commit_text(action==SelectionAction::Cancel);
        if(action!=SelectionAction::Cancel && !valid_rect(selection_)) {
            notice_=true;hint_=L"Drag to select an area first";invalidate();return;
        }
        if(GetCapture()==window_) ReleaseCapture();
        drag_=0;action_=action;finished_=true;ShowWindow(window_,SW_HIDE);
    }
    void commit_text(bool cancel=false) {
        if(!edit_) return;
        const int count=GetWindowTextLengthW(edit_);
        if(!cancel && count>0) {
            std::wstring value(std::size_t(count)+1,L'\0');
            GetWindowTextW(edit_,value.data(),count+1);value.resize(count);
            marks_.push_back({MarkTool::Text,color_,{text_origin_},value});
        }
        DestroyWindow(edit_);edit_=nullptr;SetFocus(window_);
    }
    void button(int index) {
        commit_text();
        if(index<=5) tool_=static_cast<MarkTool>(index+1);
        else if(index>=11) tool_=static_cast<MarkTool>(int(MarkTool::Redact)+index-11);
        else if(index==6) {
            static COLORREF custom[16]{};
            CHOOSECOLORW dialog{};dialog.lStructSize=sizeof(dialog);dialog.hwndOwner=window_;
            dialog.rgbResult=color_;dialog.lpCustColors=custom;dialog.Flags=CC_FULLOPEN|CC_RGBINIT;
            if(ChooseColorW(&dialog)) color_=dialog.rgbResult;
        } else if(index==7 && !marks_.empty()) marks_.pop_back();
        else if(index==8) finish(SelectionAction::Copy);
        else if(index==9) finish(SelectionAction::Save);
        else if(index==10) finish(SelectionAction::Cancel);
        invalidate();
    }
    void mouse_down(POINT p) {
        update_pointer(p);
        const int button_index=hit_button(p);
        if(button_index>=0) {button(button_index);return;}
        commit_text();
        hint_.clear();hover_=-1;notice_=false;
        anchor_=clamp_point(p);drag_start_=selection_;
        snap_pending_=valid_rect(selection_)?RECT{}:window_snap_at(snap_windows_,anchor_);
        snap_hover_={};
        resize_=hit_handle(p);
        if(resize_) drag_=3;
        else if(valid_rect(selection_) && PtInRect(&selection_,p) && tool_!=MarkTool::Select) {
            if(tool_==MarkTool::Text) {
                text_origin_=p;
                const int width=std::max(40l,std::min(420l,selection_.right-p.x));
                edit_=CreateWindowExW(WS_EX_CLIENTEDGE,L"EDIT",L"",WS_CHILD|WS_VISIBLE|ES_AUTOHSCROLL,
                    p.x,p.y,width,31,window_,nullptr,GetModuleHandleW(nullptr),nullptr);
                SendMessageW(edit_,WM_SETFONT,reinterpret_cast<WPARAM>(font_),TRUE);SetFocus(edit_);
                return;
            }
            drag_=4;current_={tool_,color_,{p},{}};
        } else if(valid_rect(selection_) && PtInRect(&selection_,p)) drag_=2;
        else {
            drag_=valid_rect(snap_pending_)?5:1;snap_hover_=snap_pending_;
            selection_={anchor_.x,anchor_.y,anchor_.x,anchor_.y};
            replaced_marks_=std::move(marks_);marks_.clear();replaced_tool_=tool_;
            tool_=MarkTool::Select;quick_copy_=(GetKeyState(VK_CONTROL)&0x8000)!=0;
        }
        SetCapture(window_);invalidate();
    }
    void mouse_move(POINT p) {
        const bool pointer_changed=update_pointer(p);
        p=clamp_point(p);
        const RECT before=selection_;
        if(drag_==5) {
            // Wait for release so window clicks still allow free dragging.
            if(std::abs(p.x-anchor_.x)<GetSystemMetrics(SM_CXDRAG)
               && std::abs(p.y-anchor_.y)<GetSystemMetrics(SM_CYDRAG)) {if(pointer_changed) invalidate_magnifier();return;}
            drag_=1;snap_hover_=snap_pending_={};
        }
        if(drag_==1) selection_=normalize_rect(anchor_,p);
        else if(drag_==2) {
            const LONG dx=std::clamp(p.x-anchor_.x,-drag_start_.left,LONG(image_.width)-drag_start_.right);
            const LONG dy=std::clamp(p.y-anchor_.y,-drag_start_.top,LONG(image_.height)-drag_start_.bottom);
            selection_=drag_start_;OffsetRect(&selection_,dx,dy);
        } else if(drag_==3) {
            RECT next=drag_start_;
            const LONG dx=p.x-anchor_.x,dy=p.y-anchor_.y;
            if(resize_&1) next.left=std::clamp(drag_start_.left+dx,0l,next.right-1);
            if(resize_&2) next.right=std::clamp(drag_start_.right+dx,next.left+1,LONG(image_.width));
            if(resize_&4) next.top=std::clamp(drag_start_.top+dy,0l,next.bottom-1);
            if(resize_&8) next.bottom=std::clamp(drag_start_.bottom+dy,next.top+1,LONG(image_.height));
            selection_=next;
        } else if(drag_==4) {
            p.x=std::clamp(p.x,selection_.left,selection_.right-1);
            p.y=std::clamp(p.y,selection_.top,selection_.bottom-1);
            if(tool_==MarkTool::Pen || tool_==MarkTool::Marker) current_.points.push_back(p);
            else if(current_.points.size()==1) current_.points.push_back(p);
            else current_.points.back()=p;
        } else {
            const int previous_hover=hover_;
            const RECT previous_snap=snap_hover_;
            snap_hover_=valid_rect(selection_)?RECT{}:window_snap_at(snap_windows_,p);
            hover_=hit_button(p);
            static const wchar_t* names[]={L"Pencil",L"Line",L"Arrow",L"Rectangle",L"Marker",L"Text",
                L"Color",L"Undo (Ctrl+Z)",L"Copy (Ctrl+C)",L"Save (Ctrl+S)",L"Cancel (Esc)",
                L"Redact (R) - opaque",L"Blur (B) - use Redact for secrets",L"Pixelate (P) - use Redact for secrets"};
            if(!notice_) hint_=hover_>=0?names[hover_]:L"";
            const int handle=hit_handle(p);
            LPCWSTR cursor=IDC_CROSS;
            if(hover_>=0) cursor=IDC_HAND;
            else if(handle==5 || handle==10) cursor=IDC_SIZENWSE;
            else if(handle==6 || handle==9) cursor=IDC_SIZENESW;
            else if(handle&3) cursor=IDC_SIZEWE;
            else if(handle&12) cursor=IDC_SIZENS;
            else if(tool_==MarkTool::Select && PtInRect(&selection_,p)) cursor=IDC_SIZEALL;
            SetCursor(LoadCursorW(nullptr,cursor));
            if(hover_==previous_hover && EqualRect(&previous_snap,&snap_hover_)) {if(pointer_changed) invalidate_magnifier();return;}
            if((hover_>=0 || valid_rect(snap_hover_)) && window_) {
                TRACKMOUSEEVENT tracking{sizeof(tracking),TME_LEAVE,window_,0};TrackMouseEvent(&tracking);
            }
        }
        if(drag_ && drag_!=4 && EqualRect(&before,&selection_)) {if(pointer_changed) invalidate_magnifier();return;}
        invalidate();
        if(drag_) UpdateWindow(window_);
    }
    void mouse_up(POINT p) {
        if(!drag_) return;
        mouse_move(p);
        const int previous=drag_;drag_=0;ReleaseCapture();
        if(previous==5) selection_=snap_pending_;
        // A stray click outside must not discard the selection; with snapping it frees the next window pick.
        if(previous==1 && !window_snapping_ && valid_rect(drag_start_)
           && selection_.right-selection_.left<GetSystemMetrics(SM_CXDRAG)
           && selection_.bottom-selection_.top<GetSystemMetrics(SM_CYDRAG)) {
            selection_=drag_start_;marks_=std::move(replaced_marks_);tool_=replaced_tool_;quick_copy_=false;
        }
        replaced_marks_.clear();
        snap_hover_=snap_pending_={};
        if(previous==2) {
            const LONG dx=selection_.left-drag_start_.left,dy=selection_.top-drag_start_.top;
            for(auto& mark:marks_) for(auto& point:mark.points) {point.x+=dx;point.y+=dy;}
        }
        if(previous==4) {marks_.push_back(std::move(current_));current_={};}
        if((previous==1 || previous==5) && quick_copy_ && valid_rect(selection_)) finish(SelectionAction::Copy);
        invalidate();
    }
    void command(UINT key) {
        if(key=='C') finish(SelectionAction::Copy);
        else if(key=='S') finish(SelectionAction::Save);
        else if(key=='A') {commit_text();selection_={0,0,LONG(image_.width),LONG(image_.height)};invalidate();}
    }
    // Windows can refuse focus, which would send these shortcuts to the app underneath.
    void register_shortcuts() {
        shortcuts_registered_=true;
        for(const auto& shortcut:selection_shortcuts)
            RegisterHotKey(window_,shortcut.id,MOD_CONTROL|MOD_NOREPEAT,shortcut.key);
    }
    void release_shortcuts() {
        if(!shortcuts_registered_) return;
        shortcuts_registered_=false;
        for(const auto& shortcut:selection_shortcuts) UnregisterHotKey(window_,shortcut.id);
    }
    void hotkey(int id) {
        if(id==selection_escape_hotkey_id) {finish(SelectionAction::Cancel);return;}
        for(const auto& shortcut:selection_shortcuts) if(shortcut.id==id) {
            SetForegroundWindow(window_);command(shortcut.key);return;
        }
    }
    void key(UINT key) {
        const bool ctrl=(GetKeyState(VK_CONTROL)&0x8000)!=0,shift=(GetKeyState(VK_SHIFT)&0x8000)!=0;
        if(key==VK_ESCAPE || (ctrl && key=='X')) {finish(SelectionAction::Cancel);return;}
        if(ctrl && (key=='A' || key=='C' || key=='S')) {command(key);return;}
        if(ctrl && key=='Z') {commit_text(true);if(!marks_.empty()) marks_.pop_back();invalidate();return;}
        if(key=='V') {tool_=MarkTool::Select;invalidate();return;}
        if(!ctrl && valid_rect(selection_) && (key=='R' || key=='B' || key=='P')) {
            commit_text();tool_=key=='R'?MarkTool::Redact:key=='B'?MarkTool::Blur:MarkTool::Pixelate;invalidate();return;
        }
        if(!valid_rect(selection_) || (key<VK_LEFT || key>VK_DOWN)) return;
        commit_text();
        const LONG dx=key==VK_LEFT?-1:key==VK_RIGHT?1:0,dy=key==VK_UP?-1:key==VK_DOWN?1:0;
        if(shift) {
            selection_.right=std::clamp(selection_.right+dx,selection_.left+1,LONG(image_.width));
            selection_.bottom=std::clamp(selection_.bottom+dy,selection_.top+1,LONG(image_.height));
        } else if(ctrl) {
            selection_.left=std::clamp(selection_.left+dx,0l,selection_.right-1);
            selection_.top=std::clamp(selection_.top+dy,0l,selection_.bottom-1);
        } else {
            const LONG x=std::clamp(dx,-selection_.left,LONG(image_.width)-selection_.right);
            const LONG y=std::clamp(dy,-selection_.top,LONG(image_.height)-selection_.bottom);
            OffsetRect(&selection_,x,y);
            for(auto& mark:marks_) for(auto& point:mark.points) {point.x+=x;point.y+=y;}
        }
        invalidate();
    }
    // GDI strokes are aliased, so icons are drawn four times larger and averaged into coverage.
    static const std::vector<std::uint8_t>& icon_mask(int index) {
        constexpr int size=24,scale=4,canvas=size*scale;
        static std::vector<std::uint8_t> masks[toolbar_buttons];
        auto& mask=masks[index];
        if(!mask.empty()) return mask;
        BITMAPINFO info{};
        info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=canvas;info.bmiHeader.biHeight=-canvas;
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        void* bits=nullptr;
        HDC dc=CreateCompatibleDC(nullptr);
        HBITMAP bitmap=dc?CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0):nullptr;
        if(!bitmap) {if(dc) DeleteDC(dc);throw std::runtime_error("Cannot draw selection toolbar.");}
        HGDIOBJ old_bitmap=SelectObject(dc,bitmap);
        const auto at=[&](double value){return int(std::lround((value+size/2.0)*scale));};
        const LOGBRUSH white_ink{BS_SOLID,RGB(255,255,255),0};
        const double width=index==1 || index==2 || index==10?2.2:index==5?2.4:1.8;
        HPEN pen=ExtCreatePen(PS_GEOMETRIC|PS_SOLID|PS_ENDCAP_ROUND|PS_JOIN_ROUND,DWORD(width*scale),&white_ink,0,nullptr);
        HBRUSH white=CreateSolidBrush(RGB(255,255,255)),black=CreateSolidBrush(RGB(0,0,0));
        HBRUSH hollow=static_cast<HBRUSH>(GetStockObject(NULL_BRUSH));
        HGDIOBJ old_pen=SelectObject(dc,pen),old_brush=SelectObject(dc,hollow);
        const auto line=[&](double a,double b,double c,double d){MoveToEx(dc,at(a),at(b),nullptr);LineTo(dc,at(c),at(d));};
        const auto shape=[&](std::initializer_list<std::pair<double,double>> points,HBRUSH fill) {
            std::vector<POINT> polygon;for(const auto& point:points) polygon.push_back({at(point.first),at(point.second)});
            SelectObject(dc,fill);Polygon(dc,polygon.data(),int(polygon.size()));SelectObject(dc,hollow);
        };
        const auto box=[&](double l,double t,double r,double b,HBRUSH fill) {
            SelectObject(dc,fill);RoundRect(dc,at(l),at(t),at(r),at(b),2*scale,2*scale);SelectObject(dc,hollow);
        };
        if(index==0) {
            shape({{-7.5,7.5},{-2.9,6.4},{7.4,-3.8},{3.8,-7.4},{-6.4,2.9}},hollow);
            line(-2.9,6.4,-6.4,2.9);line(4.9,-1.3,1.3,-4.9);
        } else if(index==1) line(-7,7,7,-7);
        else if(index==2) {line(-7,7,3,-3);shape({{8,-8},{5.5,-0.6},{0.6,-5.5}},white);}
        else if(index==3) box(-8,-6,8,6,hollow);
        else if(index==4) {
            shape({{-0.2,4.8},{8.3,-3.7},{3.7,-8.3},{-4.8,0.2}},hollow);
            shape({{-0.2,4.8},{-3.5,5.7},{-5.7,3.5},{-4.8,0.2}},white);line(-8.5,9.5,-1,9.5);
        } else if(index==5) {line(-6,-7,6,-7);line(0,-7,0,8);}
        else if(index==7) {
            MoveToEx(dc,at(-4),at(-4),nullptr);
            const POINT curve[]={{at(3),at(-4)},{at(7),at(-1)},{at(7),at(3)},{at(7),at(7)},{at(3),at(8.5)},{at(-1),at(8.5)}};
            PolyBezierTo(dc,curve,6);shape({{-9,-4},{-4,-8.5},{-4,.5}},white);
        } else if(index==8) {box(-8,-8,3,4,hollow);box(-3,-3,8,9,black);}
        else if(index==9) {
            shape({{-8,-8},{5,-8},{8,-5},{8,8},{-8,8}},hollow);
            box(-4.5,-8,3.5,-3,white);box(-5,1,5,8,hollow);
        } else if(index==10) {line(-6,-6,6,6);line(6,-6,-6,6);}
        else if(index==11) {box(-8,-5,8,5,white);line(-8,-8,8,-8);line(-8,8,8,8);}
        else if(index==12) {for(int x=-7;x<=7;x+=3) line(x,-6,x,6);line(-9,0,9,0);}
        else if(index==13) {
            for(int y=-6;y<=6;y+=6) for(int x=-6;x<=6;x+=6) box(x-2,y-2,x+2,y+2,(x+y)%12?white:hollow);
        }
        GdiFlush();
        mask.resize(size*size);
        const auto* pixels=static_cast<const std::uint8_t*>(bits);
        for(int y=0;y<size;++y) for(int x=0;x<size;++x) {
            unsigned total=0;
            for(int v=0;v<scale;++v) for(int u=0;u<scale;++u) total+=pixels[((y*scale+v)*canvas+x*scale+u)*4+1];
            mask[std::size_t(y)*size+x]=std::uint8_t(total/(scale*scale));
        }
        SelectObject(dc,old_brush);SelectObject(dc,old_pen);SelectObject(dc,old_bitmap);
        DeleteObject(pen);DeleteObject(white);DeleteObject(black);DeleteObject(bitmap);DeleteDC(dc);
        return mask;
    }
    static void draw_icon(HDC dc,int index,POINT center,COLORREF background,COLORREF ink) {
        const auto& mask=icon_mask(index);
        std::vector<std::uint8_t> pixels(mask.size()*4);
        const auto mix=[](int from,int to,int amount){return std::uint8_t(from+(to-from)*amount/255);};
        for(std::size_t i=0;i<mask.size();++i) {
            pixels[i*4]=mix(GetBValue(background),GetBValue(ink),mask[i]);
            pixels[i*4+1]=mix(GetGValue(background),GetGValue(ink),mask[i]);
            pixels[i*4+2]=mix(GetRValue(background),GetRValue(ink),mask[i]);
        }
        BITMAPINFO info{};
        info.bmiHeader.biSize=sizeof(BITMAPINFOHEADER);info.bmiHeader.biWidth=24;info.bmiHeader.biHeight=-24;
        info.bmiHeader.biPlanes=1;info.bmiHeader.biBitCount=32;info.bmiHeader.biCompression=BI_RGB;
        SetDIBitsToDevice(dc,center.x-12,center.y-12,24,24,0,0,0,24,pixels.data(),&info,DIB_RGB_COLORS);
    }
    void toolbar(HDC dc,RECT bounds,bool vertical) {
        const COLORREF face=RGB(244,244,244),hover=RGB(222,226,232),pressed=RGB(204,212,224),ink=RGB(51,51,51);
        HBRUSH face_brush=CreateSolidBrush(face),edge=CreateSolidBrush(RGB(150,150,150));
        FillRect(dc,&bounds,face_brush);FrameRect(dc,&bounds,edge);
        for(int i=0;i<(vertical?vertical_buttons:3);++i) {
            const int index=vertical?selection_tool_order[i]:i+8;
            RECT r=button_bounds(index);
            const bool active=vertical && ((index<6 && int(tool_)==index+1) || (index>=11 && int(tool_)==int(MarkTool::Redact)+index-11));
            const COLORREF background=active?pressed:index==hover_?hover:face;
            if(background!=face) {
                HBRUSH fill=CreateSolidBrush(background);
                HPEN outline=CreatePen(PS_SOLID,1,active?RGB(160,172,190):background);
                HGDIOBJ old_brush=SelectObject(dc,fill),old_pen=SelectObject(dc,outline);
                RoundRect(dc,r.left+1,r.top+1,r.right-1,r.bottom-1,6,6);
                SelectObject(dc,old_pen);SelectObject(dc,old_brush);DeleteObject(outline);DeleteObject(fill);
            }
            const POINT center{(r.left+r.right)/2,(r.top+r.bottom)/2};
            if(index==6) {
                RECT swatch{center.x-8,center.y-8,center.x+8,center.y+8};
                HBRUSH color=CreateSolidBrush(color_),frame=CreateSolidBrush(ink);
                FillRect(dc,&swatch,color);FrameRect(dc,&swatch,frame);DeleteObject(frame);DeleteObject(color);
            } else draw_icon(dc,index,center,background,ink);
        }
        DeleteObject(edge);DeleteObject(face_brush);
    }
    static LRESULT CALLBACK proc(HWND window,UINT message,WPARAM wp,LPARAM lp) {
        auto* self=reinterpret_cast<RegionSelector*>(GetWindowLongPtrW(window,GWLP_USERDATA));
        if(message==WM_NCCREATE) {
            self=static_cast<RegionSelector*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            self->window_=window;SetWindowLongPtrW(window,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
        }
        if(!self) return DefWindowProcW(window,message,wp,lp);
        try {
            switch(message) {
            case WM_PAINT: {PAINTSTRUCT paint{};HDC dc=BeginPaint(window,&paint);self->paint(dc);EndPaint(window,&paint);diagnostic_paint();return 0;}
            case WM_ERASEBKGND:return 1;
            case WM_PRINTCLIENT:self->paint(reinterpret_cast<HDC>(wp));return 0;
            case WM_LBUTTONDOWN:self->mouse_down({GET_X_LPARAM(lp),GET_Y_LPARAM(lp)});return 0;
            case WM_MOUSEMOVE:self->mouse_move({GET_X_LPARAM(lp),GET_Y_LPARAM(lp)});return 0;
            case WM_MOUSELEAVE:self->hint_.clear();self->notice_=false;self->hover_=-1;self->snap_hover_={};self->pointer_inside_=false;self->invalidate();return 0;
            case WM_LBUTTONUP:self->mouse_up({GET_X_LPARAM(lp),GET_Y_LPARAM(lp)});return 0;
            case WM_RBUTTONUP:self->commit_text(true);self->tool_=MarkTool::Select;self->invalidate();return 0;
            case WM_HOTKEY:self->hotkey(int(wp));return 0;
            case WM_ACTIVATE:if(LOWORD(wp)!=WA_INACTIVE) self->release_shortcuts();break;
            case WM_KEYDOWN:self->key(UINT(wp));return 0;
            case WM_CLOSE:self->finish(SelectionAction::Cancel);return 0;
            case WM_DISPLAYCHANGE:self->finish(SelectionAction::Cancel);return 0;
            }
        } catch(const std::exception& error) {
            MessageBoxA(window,error.what(),"LumenShot",MB_OK|MB_ICONERROR);
        }
        return DefWindowProcW(window,message,wp,lp);
    }
public:
    explicit RegionSelector(Image image,bool show_magnifier=false,bool window_snapping=false)
        :image_(std::move(image)),magnifier_enabled_(show_magnifier),window_snapping_(window_snapping) {
        if(image_.bgra.size()!=checked_pixels(image_.width,image_.height)*4)
            throw std::runtime_error("Invalid selection preview pixels.");
        font_=CreateFontW(-17,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
    }
    ~RegionSelector() {if(window_) DestroyWindow(window_);if(font_) DeleteObject(font_);}
    void cancel() {finish(SelectionAction::Cancel);}
    void paint(HDC target) {
        if(!buffer_.dc()) {
            original_.create(target,image_.width,image_.height);dimmed_.create(target,image_.width,image_.height);
            buffer_.create(target,image_.width,image_.height);
            std::memcpy(original_.pixels(),image_.bgra.data(),image_.bgra.size());
            std::memcpy(dimmed_.pixels(),image_.bgra.data(),image_.bgra.size());
            for(std::size_t i=0;i<image_.bgra.size();i+=4)
                for(int channel=0;channel<3;++channel) dimmed_.pixels()[i+channel]=std::uint8_t(image_.bgra[i+channel]*.36);
        }
        RECT clip{},dirty{},area{0,0,LONG(image_.width),LONG(image_.height)};
        if(GetClipBox(target,&clip)==ERROR || !IntersectRect(&dirty,&clip,&area)) return;
        const HDC dc=buffer_.dc();
        const int state=SaveDC(dc);IntersectClipRect(dc,dirty.left,dirty.top,dirty.right,dirty.bottom);
        const int width=dirty.right-dirty.left,height=dirty.bottom-dirty.top;
        // Frozen pixels stay in GDI surfaces; pointer updates repaint only their damaged area.
        BitBlt(dc,dirty.left,dirty.top,width,height,dimmed_.dc(),dirty.left,dirty.top,SRCCOPY);
        if(!valid_rect(selection_) && valid_rect(snap_hover_)) {
            RECT visible{};
            if(IntersectRect(&visible,&snap_hover_,&dirty))
                BitBlt(dc,visible.left,visible.top,visible.right-visible.left,visible.bottom-visible.top,
                       original_.dc(),visible.left,visible.top,SRCCOPY);
            HBRUSH outline=CreateSolidBrush(RGB(100,190,255));FrameRect(dc,&snap_hover_,outline);DeleteObject(outline);
        }
        bool privacy=false;
        if(valid_rect(selection_)) {
            const int saved=SaveDC(dc);
            IntersectClipRect(dc,selection_.left,selection_.top,selection_.right,selection_.bottom);
            RECT visible{};
            if(IntersectRect(&visible,&selection_,&dirty))
                BitBlt(dc,visible.left,visible.top,visible.right-visible.left,visible.bottom-visible.top,
                       original_.dc(),visible.left,visible.top,SRCCOPY);
            const POINT offset=drag_==2?POINT{drag_start_.left-selection_.left,drag_start_.top-selection_.top}:POINT{};
            privacy=std::any_of(marks_.begin(),marks_.end(),[](const Annotation& mark){return privacy_tool(mark.tool);})
                               || (drag_==4 && privacy_tool(current_.tool));
            if(privacy) {
                edited_.create(target,image_.width,image_.height);
                if(edited_dirty_) {
                    const HDC edited=edited_.dc();BitBlt(edited,0,0,int(image_.width),int(image_.height),original_.dc(),0,0,SRCCOPY);
                    const int state=SaveDC(edited);IntersectClipRect(edited,selection_.left,selection_.top,selection_.right,selection_.bottom);
                    for(const auto& mark:marks_) draw_annotation(edited,mark,offset);
                    if(drag_==4) draw_annotation(edited,current_);
                    RestoreDC(edited,state);GdiFlush();edited_dirty_=false;
                }
                if(valid_rect(visible)) BitBlt(dc,visible.left,visible.top,visible.right-visible.left,visible.bottom-visible.top,
                                             edited_.dc(),visible.left,visible.top,SRCCOPY);
            } else {
                for(const auto& mark:marks_) draw_annotation(dc,mark,offset);
                if(drag_==4) draw_annotation(dc,current_);
            }
            RestoreDC(dc,saved);
            HPEN pen=CreatePen(PS_DOT,1,RGB(255,255,255));
            HGDIOBJ old_pen=SelectObject(dc,pen),old_brush=SelectObject(dc,GetStockObject(HOLLOW_BRUSH));
            Rectangle(dc,selection_.left-1,selection_.top-1,selection_.right+1,selection_.bottom+1);
            SelectObject(dc,old_brush);SelectObject(dc,old_pen);DeleteObject(pen);
            for(int y=0;y<3;++y) for(int x=0;x<3;++x) if(x!=1 || y!=1) {
                const LONG px=selection_.left+(selection_.right-selection_.left)*x/2;
                const LONG py=selection_.top+(selection_.bottom-selection_.top)*y/2;
                RECT handle{px-3,py-3,px+4,py+4};FillRect(dc,&handle,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
            }
            SelectObject(dc,font_);SetBkMode(dc,OPAQUE);SetBkColor(dc,RGB(38,41,47));SetTextColor(dc,RGB(255,255,255));
            const auto size=std::to_wstring(selection_.right-selection_.left)+L" x "+std::to_wstring(selection_.bottom-selection_.top);
            if(!drag_ || !valid_rect(magnifier_))
                TextOutW(dc,selection_.left,std::max(0l,selection_.top-25),size.c_str(),int(size.size()));
            if(!drag_) {toolbar(dc,vertical_,true);toolbar(dc,horizontal_,false);}
        }
        if(!hint_.empty() && valid_rect(hint_bounds_)) {
            HBRUSH face=CreateSolidBrush(RGB(35,39,47)),edge=CreateSolidBrush(RGB(94,104,119));
            FillRect(dc,&hint_bounds_,face);FrameRect(dc,&hint_bounds_,edge);DeleteObject(face);DeleteObject(edge);
            RECT label=hint_bounds_;InflateRect(&label,-8,-5);
            SelectObject(dc,font_);SetTextColor(dc,RGB(255,255,255));SetBkMode(dc,TRANSPARENT);
            DrawTextW(dc,hint_.c_str(),int(hint_.size()),&label,DT_LEFT|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX);
        }
        draw_magnifier(dc,image_,pointer_,magnifier_,magnifier_cell_,magnifier_label_,font_,privacy?edited_.pixels():nullptr);
        RestoreDC(dc,state);
        BitBlt(target,dirty.left,dirty.top,width,height,dc,dirty.left,dirty.top,SRCCOPY);
        last_visual_=visual_bounds();
    }
    SelectionResult run(HWND,RECT screen_bounds) {
        DiagnosticTimer timing(DiagnosticStage::Selection);
        WNDCLASSW wc{};wc.lpfnWndProc=proc;wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=class_name;wc.hCursor=LoadCursorW(nullptr,IDC_CROSS);
        if(!RegisterClassW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("Cannot create selection interface.");
        snap_windows_=window_snapping_?window_snap_rectangles(screen_bounds,GetCurrentProcessId()):std::vector<RECT>{};
        // Ownership can raise or reactivate background settings.
        window_=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,class_name,L"LumenShot selection",
            WS_POPUP,screen_bounds.left,screen_bounds.top,int(image_.width),int(image_.height),
            nullptr,nullptr,wc.hInstance,this);
        if(!window_) throw std::runtime_error("Cannot open selection interface.");
        SetWindowDisplayAffinity(window_,0x11);
        const bool escape_registered=RegisterHotKey(window_,selection_escape_hotkey_id,MOD_NOREPEAT,VK_ESCAPE)!=FALSE;
        struct ReleaseKeys {
            RegionSelector& selector;bool escape;
            ~ReleaseKeys(){if(escape) UnregisterHotKey(selector.window_,selection_escape_hotkey_id);selector.release_shortcuts();}
        } release_keys{*this,escape_registered};
        ShowWindow(window_,SW_SHOW);SetForegroundWindow(window_);SetFocus(window_);
        if(GetForegroundWindow()!=window_) register_shortcuts();
        POINT pointer{};if(GetCursorPos(&pointer) && ScreenToClient(window_,&pointer)) mouse_move(pointer);
        MSG message{};
        while(!finished_) {
            const BOOL received=GetMessageW(&message,nullptr,0,0);
            if(received<=0) {if(received==0) PostQuitMessage(int(message.wParam));break;}
            if(message.message==WM_KEYDOWN && message.wParam==VK_ESCAPE) {finish(SelectionAction::Cancel);continue;}
            if(message.hwnd==edit_ && message.message==WM_KEYDOWN && (GetKeyState(VK_CONTROL)&0x8000)
               && (message.wParam=='C' || message.wParam=='S' || message.wParam=='X')) {
                key(UINT(message.wParam));continue;
            }
            if(message.hwnd==edit_ && message.message==WM_KEYDOWN && message.wParam==VK_RETURN) {
                commit_text();invalidate();continue;
            }
            TranslateMessage(&message);DispatchMessageW(&message);
        }
        commit_text(true);
        return {action_,selection_,marks_};
    }
    const Image& image() const { return image_; }
    void preview_selection(RECT rect,std::vector<Annotation> marks={}) {
        selection_=rect;marks_=std::move(marks);edited_dirty_=true;layout();last_visual_=visual_bounds();
    }
};

} // namespace hdrshot
