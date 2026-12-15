#pragma once
// Native double-buffered rendition of the approved Advanced Overlay. No WebView2.
struct HudSample {
    double capture=-1,generated=-1,present=-1,sourceUtil=-1,sourceTemp=-1,fgUtil=-1,fgTemp=-1,sourceBudget=-1,fgBudget=-1,transfer=-1,gpu=-1,pair=-1;
    UINT width=0,height=0;int quality=0;bool paused=false;
};
class Hud {
    HWND window=nullptr;bool enabled=false;int scale,opacity,corner,width,height;
    Clock::time_point lastMove=Clock::now()-1s;
    RECT previous{};std::wstring sourceName,fgName,sourceLink,fgLink;
    HudSample data;std::deque<double> capHistory,outHistory;
    static constexpr COLORREF bg=RGB(20,21,28),panel=RGB(25,25,33),line=RGB(48,48,58),muted=RGB(150,147,167),white=RGB(244,244,248),purple=RGB(181,161,255),green=RGB(115,222,180);
    static std::wstring num(double v,int decimals=0){
        if(v<0||!std::isfinite(v))return L"—";
        wchar_t b[64]{};swprintf_s(b,L"%.*f",decimals,v);return b;
    }
    static void box(HDC d,int x,int y,int w,int h,COLORREF c){
        RECT r{x,y,x+w,y+h};auto b=CreateSolidBrush(c);FillRect(d,&r,b);DeleteObject(b);
    }
    static void round(HDC d,int x,int y,int w,int h,int radius,COLORREF fill,COLORREF border){
        auto b=CreateSolidBrush(fill);auto p=CreatePen(PS_SOLID,1,border);auto ob=SelectObject(d,b);auto op=SelectObject(d,p);
        RoundRect(d,x,y,x+w,y+h,radius,radius);SelectObject(d,op);SelectObject(d,ob);DeleteObject(p);DeleteObject(b);
    }
    static void text(HDC d,int x,int y,int w,int h,std::wstring const& s,int size,COLORREF color,int weight=FW_NORMAL,UINT align=DT_LEFT){
        auto f=CreateFontW(-size,0,0,0,weight,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,ANTIALIASED_QUALITY,DEFAULT_PITCH,L"Segoe UI");
        auto old=SelectObject(d,f);SetBkMode(d,TRANSPARENT);SetTextColor(d,color);
        RECT r{x,y,x+w,y+h};DrawTextW(d,s.c_str(),-1,&r,align|DT_SINGLELINE|DT_VCENTER|DT_END_ELLIPSIS|DT_NOPREFIX);SelectObject(d,old);DeleteObject(f);
    }
    void gpu(HDC d,int y,std::wstring const& name,std::wstring const& link,bool render,double util,double temp,double budget){
        text(d,18,y,240,19,name,13,white,FW_SEMIBOLD);
        int x=render?300:264,w=render?62:98;COLORREF role=render?RGB(32,53,46):RGB(45,38,63);
        round(d,x,y+1,w,18,5,role,role);text(d,x,y+1,w,18,render?L"RENDER":L"INTERPOLATE",10,render?green:purple,FW_SEMIBOLD,DT_CENTER);
        text(d,18,y+23,230,15,num(util)+L"% utilization",11,muted);text(d,270,y+23,92,15,num(temp)+L"°C",11,muted,FW_NORMAL,DT_RIGHT);
        round(d,18,y+43,344,5,4,line,line);
        if(util>=0){int len=static_cast<int>(344*std::clamp(util,0.0,100.0)/100.0);if(len>1)round(d,18,y+43,len,5,4,render?green:purple,render?green:purple);}
        text(d,18,y+53,210,15,L"Process VRAM budget "+num(budget,1)+L"%",10,muted);text(d,224,y+53,138,15,link,10,muted,FW_NORMAL,DT_RIGHT);
    }
    void plot(HDC d,std::deque<double> const& values,COLORREF color,double top){
        if(values.size()<2)return;auto p=CreatePen(PS_SOLID,2,color);auto old=SelectObject(d,p);
        int start=342-static_cast<int>(values.size()-1)*10;
        for(size_t i=0;i<values.size();++i){int x=start+static_cast<int>(i)*10,y=206-static_cast<int>(std::clamp(values[i]/top,0.0,1.0)*48);if(i==0)MoveToEx(d,x,y,nullptr);else LineTo(d,x,y);}
        SelectObject(d,old);DeleteObject(p);
    }
    void paint(HDC d){
        box(d,0,0,380,560,bg);round(d,0,0,380,560,15,bg,RGB(80,70,94));
        round(d,18,15,29,29,7,purple,purple);
        auto b=CreateSolidBrush(RGB(23,18,41));auto p=CreatePen(PS_NULL,0,0);auto ob=SelectObject(d,b);auto op=SelectObject(d,p);
        POINT a[]{{23,22},{37,22},{31,29},{23,29}},c[]{{30,37},{36,30},{42,30},{42,37}};Polygon(d,a,4);Polygon(d,c,4);SelectObject(d,op);SelectObject(d,ob);DeleteObject(p);DeleteObject(b);
        text(d,57,15,180,29,L"SplitFrame",16,white,FW_SEMIBOLD);text(d,230,15,132,29,L"MIRAGE v0.4",10,muted,FW_NORMAL,DT_RIGHT);
        box(d,1,59,378,1,line);text(d,18,73,235,18,L"FRAME GENERATION",10,muted,FW_SEMIBOLD);
        round(d,270,73,92,22,5,RGB(32,56,47),RGB(49,82,72));text(d,270,73,92,22,data.paused?L"PAUSED":L"● ACTIVE · 2×",10,green,FW_SEMIBOLD,DT_CENTER);
        text(d,18,100,110,39,num(data.capture),35,white,FW_SEMIBOLD);text(d,136,100,110,39,data.generated>=0?L"+"+num(data.generated):L"—",35,green,FW_SEMIBOLD);text(d,254,100,108,39,num(data.present),35,purple,FW_SEMIBOLD);
        text(d,18,138,110,16,L"CAPTURE FPS",10,muted);text(d,136,138,110,16,L"GENERATED",10,muted);text(d,254,138,108,16,L"PRESENT / S",10,muted);
        round(d,18,156,344,82,7,panel,line);double top=60;for(double v:outHistory)top=std::max(top,v);for(double v:capHistory)top=std::max(top,v);
        for(int i=0;i<3;++i){box(d,42,158+i*24,310,1,line);text(d,22,151+i*24,19,14,num(top*(2-i)/2),9,muted);}
        plot(d,capHistory,green,top);plot(d,outHistory,purple,top);
        text(d,30,213,110,16,L"● Capture",10,green);text(d,140,213,115,16,L"● Present",10,purple);text(d,254,213,98,16,L"30s history",10,muted,FW_NORMAL,DT_RIGHT);
        box(d,18,252,344,1,line);text(d,18,261,344,17,L"GPU TELEMETRY",10,muted,FW_SEMIBOLD);
        gpu(d,283,sourceName,sourceLink,true,data.sourceUtil,data.sourceTemp,data.sourceBudget);gpu(d,358,fgName,fgLink,false,data.fgUtil,data.fgTemp,data.fgBudget);
        box(d,18,435,344,1,line);text(d,18,442,344,15,L"PIPELINE",10,muted,FW_SEMIBOLD);
        text(d,18,462,170,12,L"TRANSFER",10,muted);text(d,202,462,160,12,L"FG PROCESSING",10,muted);
        text(d,18,474,170,19,num(data.transfer,1)+L" MB/s",16,white,FW_SEMIBOLD);text(d,202,474,160,19,num(data.gpu,1)+L" ms",16,white,FW_SEMIBOLD);
        text(d,18,496,170,12,L"TRANSFER SIZE",10,muted);text(d,202,496,160,12,L"FRAME PAIR",10,muted);
        text(d,18,508,170,19,data.width?std::to_wstring(data.width)+L" × "+std::to_wstring(data.height):L"—",16,white,FW_SEMIBOLD);text(d,202,508,160,19,num(data.pair,1)+L" ms",16,white,FW_SEMIBOLD);
        box(d,1,534,378,1,line);text(d,18,535,155,24,data.quality==0?L"PERFORMANCE":data.quality==1?L"BALANCED":L"QUALITY",10,purple,FW_SEMIBOLD);text(d,175,535,187,24,L"Ctrl+F11 · Hide HUD",10,muted,FW_NORMAL,DT_RIGHT);
    }
    static LRESULT CALLBACK proc(HWND w,UINT m,WPARAM a,LPARAM b){
        if(m==WM_NCCREATE){auto c=reinterpret_cast<CREATESTRUCTW*>(b);SetWindowLongPtrW(w,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(c->lpCreateParams));}
        auto self=reinterpret_cast<Hud*>(GetWindowLongPtrW(w,GWLP_USERDATA));
        if(m==WM_NCHITTEST)return HTTRANSPARENT;if(m==WM_MOUSEACTIVATE)return MA_NOACTIVATE;if(m==WM_ERASEBKGND)return 1;
        if(m==WM_PAINT&&self){PAINTSTRUCT ps{};HDC d=BeginPaint(w,&ps);HDC mem=CreateCompatibleDC(d);HBITMAP bm=CreateCompatibleBitmap(d,380,560);
            if(mem&&bm){auto old=SelectObject(mem,bm);self->paint(mem);SetStretchBltMode(d,HALFTONE);StretchBlt(d,0,0,self->width,self->height,mem,0,0,380,560,SRCCOPY);SelectObject(mem,old);}
            if(bm)DeleteObject(bm);if(mem)DeleteDC(mem);EndPaint(w,&ps);return 0;}
        return DefWindowProcW(w,m,a,b);
    }
public:
    Hud(bool show,int size,int alpha,int position,std::wstring source,std::wstring fg,std::wstring sl,std::wstring fl):enabled(show),scale(size),opacity(alpha),corner(position),width(380*size/100),height(560*size/100),sourceName(std::move(source)),fgName(std::move(fg)),sourceLink(std::move(sl)),fgLink(std::move(fl)){
        WNDCLASSW c{};c.lpfnWndProc=proc;c.hInstance=GetModuleHandleW(nullptr);c.lpszClassName=L"SplitFrameAdvancedHud";
        if(!RegisterClassW(&c)&&GetLastError()!=ERROR_CLASS_ALREADY_EXISTS)return;
        window=CreateWindowExW(WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TOPMOST,c.lpszClassName,L"SplitFrame Advanced HUD",WS_POPUP,0,0,width,height,nullptr,nullptr,c.hInstance,this);
        if(window){SetLayeredWindowAttributes(window,0,static_cast<BYTE>(255*opacity/100),LWA_ALPHA);SetWindowDisplayAffinity(window,0x11);HRGN r=CreateRoundRectRgn(0,0,width+1,height+1,15*scale/100,15*scale/100);if(r&&!SetWindowRgn(window,r,FALSE))DeleteObject(r);}
    }
    ~Hud(){if(window)DestroyWindow(window);}
    void hide(){if(window)ShowWindow(window,SW_HIDE);}
    void toggle(){enabled=!enabled;if(!enabled)hide();else lastMove=Clock::now()-1s;}
    void move(HWND dest){
        if(!window||!enabled||!IsWindowVisible(dest)||IsIconic(dest)){hide();return;}
        auto now=Clock::now();if(now-lastMove<200ms&&IsWindowVisible(window))return;lastMove=now;RECT r{};GetWindowRect(dest,&r);
        MONITORINFO mi{};mi.cbSize=sizeof(mi);if(GetMonitorInfoW(MonitorFromWindow(dest,MONITOR_DEFAULTTONEAREST),&mi)){
            RECT area=mi.rcWork;LONG x=(corner&1)?r.right-width-14:r.left+14,y=(corner&2)?r.bottom-height-14:r.top+14;
            x=std::clamp(x,area.left,std::max(area.left,area.right-width));y=std::clamp(y,area.top,std::max(area.top,area.bottom-height));RECT target{x,y,x+width,y+height};
            if(!EqualRect(&target,&previous)||!IsWindowVisible(window))SetWindowPos(window,HWND_TOPMOST,x,y,width,height,SWP_NOACTIVATE|SWP_SHOWWINDOW);previous=target;}
    }
    void update(HudSample const& s){data=s;if(s.capture>=0&&s.present>=0){capHistory.push_back(s.capture);outHistory.push_back(s.present);while(capHistory.size()>30){capHistory.pop_front();outHistory.pop_front();}}if(window&&enabled)InvalidateRect(window,nullptr,FALSE);}
};
