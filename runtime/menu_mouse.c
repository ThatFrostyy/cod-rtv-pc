// Mouse control for the game's own menus. Items are found and selected through the menu code's own methods, so
// scrolling and script callbacks behave as they do with the D-pad. Clicks become pad buttons.
#include "ge.h"

// Widget: +0 parent, +48 method table, +4c/+50 child array (text widgets: string), +64 selected index, +84 wraps around.
enum {
  M_BUTTON=0x34, M_AXIS=0x3c, M_CHILD=0x64, M_SIZE=0x8c, M_SELECT=0x164, M_GET_INDEX=0x16c, M_STEP=0x174,
  GET_CHILD=0x0892e8c0, GET_INDEX=0x08941ee8, STEP_X=0x0893095c, STEP_Y=0x0893e14c,
  BUTTON_PRESS=0x08940260, FACE_BUTTON_PRESS=0x089408e0,
  TEXT_METHODS=0x08b219f4, TOP_ROOT=0x0893d060, IS_VISIBLE=0x0893f064, IS_ENABLED=0x0893f018, TO_SCREEN=0x08930f84,
  SCROLLING_AXIS=0x08942b54, IS_IN_VIEW=0x08934a38, SCROLL_BY=0x08934f68, MOVE_SOUND=0x0894193c,
  MAX_DEPTH=12, SCRATCH=64
};
typedef struct { float left,right,bottom,top; } Box;
typedef struct { u32 list; int index; } Step;
typedef struct { Step path[MAX_DEPTH]; int depth; } Hit;
typedef struct { CPU *c; float x,y; Step path[MAX_DEPTH]; Hit hit; int choices, dump; u32 prompt, prompts; } Search;

static u32 call(CPU *c,u32 fn,u32 a0,u32 a1,u32 a2) {
  CPU saved=*c;
  c->r[29]-=SCRATCH;
  A0=a0; A1=a1; A2=a2;
  call_ind(c,fn);
  u32 result=c->r[2];
  *c=saved;
  return result;
}
static u32 slot(u32 widget,u32 offset) { return LD32(LD32(widget+0x48)+offset); }
static u32 method(CPU *c,u32 widget,u32 offset,u32 a1,u32 a2) {
  return call(c,slot(widget,offset),widget+(s32)(s16)LD16(LD32(widget+0x48)+offset-4),a1,a2);
}
static int is_button(u32 widget) { return slot(widget,M_BUTTON)==BUTTON_PRESS || slot(widget,M_BUTTON)==FACE_BUTTON_PRESS; }
static int is_list(u32 widget) { return slot(widget,M_GET_INDEX)==GET_INDEX; }

// Screen coordinates run from -1 to 1 with y up. Widget sizes are half extents in that space.
static Box bounds(CPU *c,u32 widget) {
  u32 out=c->r[29]-SCRATCH+32, origin=out+8;   // above the callee's frame
  ST32(origin,0); ST32(origin+4,0);
  call(c,TO_SCREEN,widget,out,origin);
  float x=bf(LD32(out)), y=bf(LD32(out+4));
  method(c,widget,M_SIZE,out,0);
  float w=fabsf(bf(LD32(out))), h=fabsf(bf(LD32(out+4)));
  return (Box){x-w,x+w,y-h,y+h};
}
static void join(Box *a,Box b) {
  a->left=fminf(a->left,b.left); a->right=fmaxf(a->right,b.right);
  a->bottom=fminf(a->bottom,b.bottom); a->top=fmaxf(a->top,b.top);
}

static int inside(const Search *s,Box b) { return s->x>=b.left && s->x<=b.right && s->y>=b.bottom && s->y<=b.top; }

// The PSP button behind a key name made by pcKey in pc_menu.c, such as "[Enter] ".
static u32 prompt_button(u32 widget) {
  static const struct { const char *key; u32 button; } keys[]={
    {"[Enter]",0x4000},{"[Backspace]",0x2000},{"[Esc]",8},{"[T]",0x1000},{"[Up]",0x10},{"[Down]",0x40}};
  if (LD32(widget+0x48)!=TEXT_METHODS) return 0;
  u32 text=LD32(widget+0x4c), size=LD32(widget+0x50)-text;
  for (size_t i=0;i<sizeof keys/sizeof *keys;i++) {
    size_t n=strlen(keys[i].key), same=0;
    while (same<n && n<=size && LD8(text+same)==(u8)keys[i].key[same]) ++same;
    if (same==n) return keys[i].button;
  }
  return 0;
}

// Returns whether the widget offers a choice. Its box covers everything it shows: a button's own size leaves out its label.
static int search(Search *s,u32 widget,int depth,Box *box) {
  CPU *c=s->c;
  *box=bounds(c,widget);
  if (s->dump) rtv_log("menu %*s%08x methods %08x x %.3f..%.3f y %.3f..%.3f\n",depth*2,"",widget,LD32(widget+0x48),
                       box->left,box->right,box->bottom,box->top);
  if (slot(widget,M_CHILD)!=GET_CHILD || depth>=MAX_DEPTH) return 0;
  int choice=is_button(widget);
  int list=is_list(widget), rows=list && slot(widget,M_STEP)==STEP_Y, columns=list && slot(widget,M_STEP)==STEP_X;
  Box own=*box;
  for (u32 i=0;i<(LD32(widget+0x50)-LD32(widget+0x4c))/4;i++) {
    u32 item=LD32(LD32(widget+0x4c)+i*4);
    if (!call(c,IS_VISIBLE,item,0,0)) continue;
    s->path[depth]=(Step){list ? widget : 0,(int)i};
    Box area;
    int usable=search(s,item,depth+1,&area) || columns;
    join(box,area);
    u32 button=columns ? prompt_button(item) : 0;
    if (button) {
      s->prompts|=button;
      if (LD32(widget+0x4c)+i*4+4<LD32(widget+0x50)) join(&area,bounds(c,LD32(LD32(widget+0x4c)+i*4+4)));   // its caption
      if (inside(s,area)) s->prompt=button;
    }
    if (!usable || !call(c,IS_ENABLED,item,0,0)) continue;
    choice=1;
    if (!rows && !columns && !(list && is_button(item))) continue;   // the mission list places its buttons by hand
    ++s->choices;
    if (rows) {                                          // the row's caption is a separate widget beside it
      area.left=fminf(area.left,own.left); area.right=fmaxf(area.right,own.right);
      float extra=0.055f-(area.top-area.bottom)/2;       // sliders are thinner than a line of text
      if (extra>0) { area.top+=extra; area.bottom-=extra; }
    }
    if (!inside(s,area)) continue;
    if (s->hit.depth>depth+1) continue;                  // already found something inside this item
    s->path[depth]=(Step){widget,(int)i};
    memcpy(s->hit.path,s->path,sizeof s->path);
    s->hit.depth=depth+1;
  }
  return choice;
}

// The same steps as the D-pad handler f_08942b54: scroll the item into view, select it, play the movement sound.
static void select_item(CPU *c,Step step) {
  int current=(int)LD32(step.list+0x64);
  if (current==step.index) return;
  u32 scroller=step.list+0x88;
  if (slot(step.list,M_AXIS)==SCROLLING_AXIS && !call(c,IS_IN_VIEW,scroller,0,(u32)step.index))
    call(c,SCROLL_BY,scroller,(u32)(step.index-current),0);
  u32 direction=c->r[29]-SCRATCH+32;
  ST32(direction,0); ST32(direction+4,0);
  method(c,step.list,M_SELECT,(u32)step.index,direction);
  call(c,MOVE_SOUND,step.list,0,0);
}

static void use_pointer(CPU *c,u32 root,int events,float x,float y,int dump) {
  Search s={.c=c,.x=x,.y=y,.dump=dump};
  Box all;
  search(&s,root,0,&all);
  if (events & POINTER_BACK) { input_pulse(0x2000); return; }
  if ((events & POINTER_CLICK) && s.prompt) { input_pulse(s.prompt); return; }
  if (!s.hit.depth) {
    // "Press to continue" screens take a click anywhere. Questions that can be cancelled need one on the prompt.
    if ((events & POINTER_CLICK) && !s.choices && !(s.prompts & 0x2000)) input_pulse(0x4000);
    return;
  }
  // The last step may be a value shown one at a time (Yes/No or a slider). Rows select it, clicks change it.
  int depth=s.hit.depth;
  static u32 dragged;                                    // slider being held: passing over other rows leaves them alone
  int dragging=(events & POINTER_DOWN) && !(events & POINTER_CLICK);
  u32 list=0;
  for (int i=0;i<depth;i++) {
    u32 row=s.hit.path[i].list;
    if (!row) continue;
    if (!dragging) select_item(c,s.hit.path[i]);
    u32 item=LD32(LD32(row+0x4c)+s.hit.path[i].index*4);
    if (is_list(item) && slot(item,M_STEP)==STEP_X) list=item;
    if (slot(row,M_STEP)==STEP_X) list=row;
  }
  if (events & POINTER_CLICK) dragged=list;
  if (dragging && list!=dragged) return;
  if (list) {
    u32 children=LD32(list+0x4c), count=(LD32(list+0x50)-children)/4, shown=0;
    for (u32 i=0;i<count;i++) shown+=call(c,IS_VISIBLE,LD32(children+i*4),0,0)!=0;
    if (shown==1 && count>1) {
      u32 value=LD32(children+LD32(list+0x64)*4);
      if (slot(value,M_CHILD)!=GET_CHILD) {              // a slider is a list of bar textures
        Box bar=bounds(c,value);
        if (events & (POINTER_CLICK|POINTER_DOWN)) {
          int index=(int)floorf((x-bar.left)/(bar.right-bar.left)*(float)count);
          if (x>=bar.left-0.05f && x<=bar.right+0.05f)
            select_item(c,(Step){list,index<0 ? 0 : index>=(int)count ? (int)count-1 : index});
        }
      } else if (events & POINTER_CLICK) {
        Box label=bounds(c,value);
        input_pulse(!LD8(list+0x84) && x<(label.left+label.right)/2 ? 0x80 : 0x20);
      }
      return;
    }
  }
  if (events & POINTER_CLICK) input_pulse(0x4000);
}

void __real_f_0893d6d8(CPU *c);
void __wrap_f_0893d6d8(CPU *c) {
  static int debug=-1;
  static unsigned last_dump;
  if (debug<0) debug=getenv("RTV_MENUDBG")!=NULL;
  u32 root=LD8(A0+0x68) ? 0 : call(c,TOP_ROOT,A0,0,0);
  input_menu(root!=0);
  float x,y;
  int events=plat_pointer(&x,&y), dump=debug && g_present_count/150!=last_dump;
  last_dump=g_present_count/150;
  if (root && (events || dump)) use_pointer(c,root,events,x,y,dump);
  __real_f_0893d6d8(c);
}
