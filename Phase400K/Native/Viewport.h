/* Only the foreground game viewport receives the editor controls, and only
   during active DIY controls. Do not capture text, system-wide events or key history. */
#include <commctrl.h>
typedef BOOL (WINAPI *Install)(HWND,SUBCLASSPROC,UINT_PTR,DWORD_PTR);
typedef BOOL (WINAPI *Remove)(HWND,SUBCLASSPROC,UINT_PTR);
typedef LRESULT (WINAPI *Next)(HWND,UINT,WPARAM,LPARAM);
static struct {
    HWND hwnd;
    Remove remove;
    Next next;
    const char *queue[32];
    char pageActions[32][64];
    int page,studio,numeric,dx,dy,toolbar,over;
    int count;
    int left,right,middle,orbitX,orbitY;
} input;

static void push_action(const char *cmd){
    if (input.count<32) input.queue[input.count++]=cmd;
}
static void page_action(HWND h,const char *cmd,int x,int y){
    RECT r;
    if(!GetClientRect(h,&r)||r.right<=0||r.bottom<=0)return;
    if(input.count && !strcmp(cmd,"move") && !strncmp(input.queue[input.count-1],"move ",5))input.count--;
    if(input.count>=32){input.count=0;push_action("cancelDrag");input.left=0;return;}
    char *out=input.pageActions[input.count];
    snprintf(out,64,"%s %d %d %ld %ld %d",cmd,x,y,r.right,r.bottom,(GetKeyState(VK_SHIFT)&0x8000)!=0);
    push_action(out);
}
static int footer_hit(HWND h,LPARAM pos){
    RECT r;
    if(!GetClientRect(h,&r)||r.right<1||r.bottom<1)return 0;
    double sx=r.right/960.,sy=r.bottom/540.,s=sx<sy?sx:sy;
    double x=(short)LOWORD(pos)/s-38.,y=(r.bottom-(short)HIWORD(pos))/s;
    if(input.toolbar==2) {
        /* Base-page fallback uses the centred page coordinate system. */
        x=((short)LOWORD(pos)-r.right*.5)/s+480.-190.;
        y=((short)HIWORD(pos)-r.bottom*.5)/s+270.;
        if(y<482 || y>=502)return 0;
    } else if(y<2||y>28)return 0;
    // Same 960 x 540 design space, left inset and pitch as DIYBaseToolbar.
    if(x<0 || x>=510)return 0;
    int cell=(int)(x/85);
    static const int commands[]={2,1,3,4,5,6}; /* L, P, K, J, O, U */
    return x-cell*85<76?commands[cell]:0;
}
static LRESULT CALLBACK events(HWND h,UINT msg,WPARAM w,LPARAM l,UINT_PTR id,DWORD_PTR data) {
    if (msg==WM_NCDESTROY) {
        input.remove(h,events,id);
        input.hwnd=NULL;
    }
    if (msg==WM_KILLFOCUS || (input.page && input.left && (msg==WM_MOUSELEAVE || msg==WM_CAPTURECHANGED))) {
        input.left=input.right=input.count=0;
        input.middle=input.orbitX=input.orbitY=input.dx=input.dy=0;
        push_action(input.page?"cancelDrag":"lost");
    }
    if (h==input.hwnd && h==GetForegroundWindow()) {
        /* B opens the native base screen. While editing, forwarding it also
           starts a menu transition under the temporary camera / page editor.
           Leave the idle toolbar and normal gameplay alone. */
        if(!input.toolbar && w=='B' &&
           (msg==WM_KEYDOWN || msg==WM_KEYUP || msg==WM_SYSKEYDOWN || msg==WM_SYSKEYUP))
            return 0;
        if(input.toolbar){
            if(msg==WM_KEYDOWN && (w=='P'||w=='L'||w=='K'||w=='J'||w=='O'||w=='U') && !(GetKeyState(VK_CONTROL)&0x8000) && !(GetKeyState(VK_SHIFT)&0x8000)){
                if(!(l&(1u<<30)))push_action(w=='P'?"open":w=='K'?"construct":w=='J'?"markers":w=='O'?"optimize":w=='U'?"overview":"layout");
                return 0;
            }
            if(msg==WM_MOUSEMOVE){
                int over=footer_hit(h,l);
                if(over!=input.over){input.over=over;push_action(over==1?"plan":over==2?"edit":over==3?"build":over==4?"marks":over==5?"opt":over==6?"auto":"idle");}
            }
            if(msg==WM_LBUTTONDOWN || msg==WM_LBUTTONDBLCLK){
                input.left=footer_hit(h,l);
                if(input.left)return 0;
            }
            if(msg==WM_LBUTTONUP && input.left){
                if(footer_hit(h,l)==input.left)push_action(input.left==1?"open":input.left==3?"construct":input.left==4?"markers":input.left==5?"optimize":input.left==6?"overview":"layout");
                input.left=0;return 0;
            }
            return input.next(h,msg,w,l);
        }
        if(input.page){
            int x=(short)LOWORD(l),y=(short)HIWORD(l);
            if(msg==WM_LBUTTONDOWN || msg==WM_LBUTTONDBLCLK){
                input.left=1;page_action(h,"down",x,y);return 0;
            }
            if(msg==WM_LBUTTONUP){
                if(input.left)page_action(h,"up",x,y);
                input.left=0;return 0;
            }
            if(msg==WM_MOUSEMOVE && !input.left)page_action(h,"move",x,y);
            if(msg==WM_MOUSEMOVE && input.left){
                if(w&MK_LBUTTON)page_action(h,"move",x,y);
            }
            if(input.left && w==VK_SHIFT && (msg==WM_KEYDOWN||msg==WM_KEYUP)) {
                POINT pt;
                if(GetCursorPos(&pt)&&ScreenToClient(h,&pt))page_action(h,"move",pt.x,pt.y);
            }
            if(msg==WM_MOUSEWHEEL){
                POINT p={x,y};
                if(ScreenToClient(h,&p))page_action(h,GET_WHEEL_DELTA_WPARAM(w)>0?"plus":"minus",p.x,p.y);
                return 0;
            }
            if(msg==WM_KEYDOWN||msg==WM_SYSKEYDOWN){
                const char *cmd=w==VK_ESCAPE?"esc":NULL;
                if(msg==WM_KEYDOWN) {
                    if(w=='S')cmd="save";
                    if(w=='Y')cmd="redo";
                    if(w=='Z')cmd="undo";
                    if(w=='R')cmd="reset";
                    if(w=='X')cmd="cancel";
                }
                if(cmd){if(!(l&(1u<<30)))push_action(cmd);return 0;}
            }
            return input.next(h,msg,w,l);
        }
        if((msg==WM_KEYUP || msg==WM_SYSKEYUP) && w==VK_SHIFT)push_action("shiftUp");
        if(input.studio && msg==WM_INPUT) {
            RAWINPUT raw;
            UINT bytes=sizeof(raw);
            if(GetRawInputData((HRAWINPUT)l,RID_INPUT,&raw,&bytes,sizeof(RAWINPUTHEADER))==sizeof(raw)
                && raw.header.dwType==RIM_TYPEMOUSE && !(raw.data.mouse.usFlags&MOUSE_MOVE_ABSOLUTE)){
                if(input.middle) {
                    input.orbitX+=raw.data.mouse.lLastX;
                    input.orbitY+=raw.data.mouse.lLastY;
                } else {
                    input.dx+=raw.data.mouse.lLastX;
                    input.dy+=raw.data.mouse.lLastY;
                }
            }
        }
        int alt=(GetKeyState(VK_MENU)&0x8000)!=0;
        if(input.numeric && !alt && (msg==WM_KEYDOWN || msg==WM_KEYUP)){
            static const char *digit[]={"keyn10","keyn1","keyn2","keyn3","keyn4","keyn5","keyn6","keyn7","keyn8","keyn9"};
            const char *code=(w>='0'&&w<='9')?digit[w-'0']:(w>=VK_NUMPAD0&&w<=VK_NUMPAD9)?digit[w-VK_NUMPAD0]:
                (w==VK_DECIMAL||w==VK_OEM_PERIOD)?"keyn11":(w==VK_SUBTRACT||w==VK_OEM_MINUS)?"keyn12":
                w==VK_BACK?"keyn13":w==VK_DELETE?"keyn14":w==VK_RETURN?"keyexact":NULL;
            if(code){if(msg==WM_KEYDOWN && !(l&(1u<<30)))push_action(code);return 0;}
        }
        if(input.studio && (msg==WM_MBUTTONDOWN || msg==WM_MBUTTONDBLCLK || msg==WM_MBUTTONUP)){
            input.middle=msg!=WM_MBUTTONUP;
            return 0;
        }
        if(input.studio && !alt && (w=='Q'||w=='E') && (msg==WM_KEYDOWN||msg==WM_KEYUP))return 0;
        if (msg==WM_LBUTTONUP && input.left) {input.left=0;return 0;}
        if (msg==WM_RBUTTONUP && input.right) {input.right=0;return 0;}
        if (msg==WM_LBUTTONDOWN || msg==WM_LBUTTONDBLCLK) {
            push_action(alt?"pick":(GetKeyState(VK_SHIFT)&0x8000)?"multi":"place");
            input.left=1;return 0;
        }
        if (msg==WM_RBUTTONDOWN || msg==WM_RBUTTONDBLCLK) {
            push_action("cancel");input.right=1;return 0;
        }
        if(input.studio && msg==WM_MOUSEWHEEL && !alt) {
            push_action(GET_WHEEL_DELTA_WPARAM(w)>0?"near":"far");
            return 0;
        }
        if(input.studio && (msg==WM_KEYDOWN||msg==WM_SYSKEYDOWN||msg==WM_KEYUP||msg==WM_SYSKEYUP)
            && (w=='W'||w=='A'||w=='S'||w=='D'))return 0;
        if (msg==WM_MOUSEWHEEL && alt) {
            int wheel=GET_WHEEL_DELTA_WPARAM(w);
            if(wheel)push_action(wheel>0?"prev":"next");
            return 0;
        }
        if(msg==WM_KEYDOWN || msg==WM_SYSKEYDOWN) {
            const char *cmd=w==VK_ESCAPE?"exit":NULL;
            if(alt) switch(w){
                case '1':cmd="Small";break;
                case '2':cmd="Indoor";break;
                case '3':cmd="Large";break;
                case '6':cmd="Parking";break;
                case 'Z':cmd="level";break;
                case '5':cmd="palette";break;
                case 'V':cmd="aerial";break;
                case 'H':cmd="hide";break;
                case 'R':cmd="raise";break;
                case 'F':cmd="lower";break;
                case '4':cmd="delete";break;
                case '0':cmd="save";break;
                case 'G':cmd="snap";break;
                case 'Q':cmd="ccw";break;
                case 'E':cmd="cw";break;
                case VK_BACK:cmd="undo";break;
                case 'Y':cmd="redo";break;
                case 'P':cmd="preview";break;
                case 'M':cmd="tools";break;
                case 'N':cmd="blueprints";break;
            }
            if(cmd){if(!(l&(1u<<30)))push_action(cmd);return 0;}
        }
    }
    return input.next(h,msg,w,l);
}
// Only poll navigation keys for the active planning window.
static int studio(lua_State *L){
    HWND h=input.hwnd;
    input.studio=h && !input.page && lua_toboolean(L,1);
    input.numeric=input.studio && lua_toboolean(L,2);
    if(!input.studio || GetForegroundWindow()!=h){input.middle=input.orbitX=input.orbitY=input.dx=input.dy=0;return 0;}
    lua_pushinteger(L,input.dx);lua_pushinteger(L,input.dy);
    input.dx=input.dy=0;
    lua_pushinteger(L,((GetKeyState('D')&0x8000)!=0)-((GetKeyState('A')&0x8000)!=0));
    lua_pushinteger(L,((GetKeyState('W')&0x8000)!=0)-((GetKeyState('S')&0x8000)!=0));
    int alt=(GetKeyState(VK_MENU)&0x8000)!=0;
    lua_pushinteger(L,alt?0:((GetKeyState('E')&0x8000)!=0)-((GetKeyState('Q')&0x8000)!=0));
    lua_pushinteger(L,input.orbitX);lua_pushinteger(L,input.orbitY);
    lua_pushboolean(L,input.middle);
    lua_pushboolean(L,input.left);
    lua_pushboolean(L,(GetKeyState(VK_SHIFT)&0x8000)!=0);
    input.orbitX=input.orbitY=0;
    return 10;
}
static int viewport(lua_State *L){
    if(lua_isnoneornil(L,1)){
        int n=input.count;
        luaL_checkstack(L,n,"Viewport queue");
        for(int i=0;i<n;i++)lua_pushstring(L,input.queue[i]);
        input.count=0;
        return n;
    }
    if(!lua_toboolean(L,1)) {
        if(input.hwnd && !input.remove(input.hwnd,events,1))return fail(L,"Viewport release failed");
        input.hwnd=NULL;
        input.middle=input.orbitX=input.orbitY=input.studio=input.numeric=input.dx=input.dy=0;
        input.left=input.right=input.count=0;
    } else if(!input.hwnd) {
        HWND h=GetForegroundWindow();
        DWORD pid=0;
        if (!h || GetWindowThreadProcessId(h,&pid)!=GetCurrentThreadId() || pid!=GetCurrentProcessId())
            return fail(L,"Game viewport is not active on game thread");
        static HMODULE lib;
        if(!lib) lib=LoadLibraryExW(L"comctl32.dll",NULL,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!lib) return fail(L,"Cannot load common controls");
        Install add=(Install)GetProcAddress(lib,"SetWindowSubclass");
        input.remove=(Remove)GetProcAddress(lib,"RemoveWindowSubclass");
        input.next=(Next)GetProcAddress(lib,"DefSubclassProc");
        if(!add || !input.remove || !input.next)
            return fail(L,"Missing common control exports");
        if(!add(h,events,1,0))return fail(L,"Game viewport did not accept event callbacks");
        input.page=lua_toboolean(L,2);
        input.toolbar=lua_toboolean(L,3)?(lua_toboolean(L,4)?2:1):0;input.over=0;
        input.hwnd=h;
    }
    lua_pushboolean(L,1);
    return 1;
}
