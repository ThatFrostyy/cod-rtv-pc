// Patch only the in-memory copy of lua.res. Keep the byte size of every
// source record so the resource index and guest read boundaries stay valid.
#include "rtv_hle.h"

static int replace(char *begin, char *end, const char *lua) {
  size_t n = strlen(lua);
  if (!begin || !end || end < begin || (size_t)(end-begin) < n) return 0;
  memcpy(begin,lua,n);
  memset(begin+n,' ',end-begin-n);
  return 1;
}

// The stock script has two footer layouts plus the mission loading prompt.
// Return the text widget, since some menus change its opacity dynamically.
static const char helpers[] =
  "function pcKey(row,key)\n"
  " return row:createWidget('text',{text='['..key..'] ',enabled=false,"
  "font=g_menuSmallFont,scale=.86,color=g_menu_Main_TextColor_Selected,"
  "offset=makeVector(0,toY(4))})\nend\n"
  "function pcIcon(row,path)\n"
  " if string.find(path,'button_x') then return pcKey(row,'Enter') end\n"
  " if string.find(path,'button_o') then return pcKey(row,'Backspace') end\n"
  " if string.find(path,'dpad') then return pcKey(row,'Arrows') end\n"
  " return row:createWidget('texture',{texture=path,enabled=false})\nend\n"
  "function pcSchemes(row)\n"
  " local box=row:createWidget('container',{enabled=false,hAlign=g_LEFT,size=makeVector(toX(158),toY(20))})\n"
  " box:createWidget('text',{text=dialogueLines.sec_menu_controls.menu_controls_schemes.text,"
  "enabled=false,hAlign=g_LEFT,vAlign=g_CENTER,font=g_menuFont,color=g_menu_Main_TextColor_Disable})\n"
  " box:createWidget('texture',{texture='',enabled=false,hAlign=g_LEFT,vAlign=g_CENTER,"
  "size=makeVector(toX(144),toY(1)),offset=makeVector(0,-toY(4)),color=g_lineColor})\nend\n"
  "local keys={interact='E',grenade='G',reload='R',movement='WASD',ironsights='RMB',"
  "firemelee='LMB',switchweapon='1-3',stanceup='C',stancedown='C',pause='Esc',objectives='Tab',"
  "previousweapon='1-3',nextweapon='1-3',changestance='C',strafeleft='A',straferight='D'}\n"
  "function iconText(s)\n"
  " for k,v in pairs(keys) do s=string.gsub(s,'<'..k..'>','['..v..']') end\n"
  " return s\nend\n";

// Replace the icon call only. Keep the game's localized action label.
static int icon(char *script, const char *texture, const char *call) {
  char *p=strstr(script,texture);
  if (!p) return 0;
  char *start=p;
  while (start>script && strncmp(start,"showIcon:createWidget",21) &&
         strncmp(start,"hCont:createWidget",18)) --start;
  char *end=strstr(p,"} )");
  return start!=script && end && replace(start,end+3,call);
}

int pc_menu_patch(char *data, size_t size) {
  int count=0;
  for (size_t pos=0;pos<size;) {
    char *s=data+pos, *end=memchr(s,0,size-pos);
    if (!end) break;
    pos=(size_t)(end-data)+1;
    if (end-s<64) continue;
    if (strstr(s,"function addHeaderInfo (headerOptions)")) {
      if (!replace(strstr(s,"local iconMapping ="),strstr(s,"function fixLineBreak"),helpers)) return 0;
      char *space=strstr(s,"text=\"   \",");
      if (space) replace(space,space+strlen("text=\"   \","),"text=' ',");
      count+=icon(s,"texture=path.common..buttonX,", "pcKey(showIcon,'Enter')");
      count+=icon(s,"texture=path.common..buttonX,", "pcKey(showIcon,'Enter')");
      count+=icon(s,"texture=path.common..buttonO,", "pcKey(showIcon,'Backspace')");
      count+=icon(s,"texture=path.common..arrowsDpad,", "pcKey(showIcon,'Arrows')");
      count+=icon(s,"texture=path.common..dpadDown,", "pcKey(showIcon,'Down')");
      count+=icon(s,"texture=path.common..dpadUp,", "pcKey(showIcon,'Up')");
      count+=icon(s,"texture=path.common..buttonStart,", "pcKey(showIcon,'Esc')");
      count+=icon(s,"texture=path.common..buttonTriangle,", "pcKey(showIcon,'T')");
      count+=icon(s,"texture=IconInfo.icontexture,", "pcIcon(showIcon,IconInfo.icontexture)");
    }
    if (strstr(s,"texture=inGamePath..\"button_x.tif\""))
      count+=icon(s,"texture=inGamePath..\"button_x.tif\"", "pcKey(hCont,'Enter')");
    char *p=strstr(s,"click=goto_Menu_Controls,");
    if (p) {
      char *start=p;
      while (start>s && strncmp(start,"btnCtr:createWidget",19)) --start;
      char *stop=strstr(p,"} )");
      if (start!=s && stop) count+=replace(start,stop+3,"pcSchemes(btnCtr)");
    }
    // A profile imported from the PSP may have a different face-button map.
    const char *map="setKeyMap(g_ControlSet[\"set\"..tostring(save.controlScheme+1)][\"controlMapping\"])";
    if ((p=strstr(s,map))) replace(p,p+strlen(map),"save.controlScheme=0 setKeyMap('default scheme')");
  }
  return count==12;
}
