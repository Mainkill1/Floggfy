// Exercise the real Windows console/input APIs with a deterministic progress source.
#include "../native/tooling/reorganizer_console.h"
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <atomic>
#include <chrono>
#include <fstream>
#include <thread>

namespace {
HANDLE input,output;
std::ofstream log_file;
std::atomic<int> calls{0},release_stage{0},funding_calls{0};
bool fail_next_paint=false,clip_next_paint=false;unsigned paint_calls=0;
void Check(bool condition,const char* message) {
    if(!condition){log_file<<"FAILED: "<<message<<std::endl;ExitProcess(1);}
}
std::wstring Screen() {
    CONSOLE_SCREEN_BUFFER_INFO info{};GetConsoleScreenBufferInfo(output,&info);
    std::wstring text;
    for(SHORT y=info.srWindow.Top;y<=info.srWindow.Bottom;++y) {
        const SHORT width=info.srWindow.Right-info.srWindow.Left+1;
        std::vector<CHAR_INFO> cells(width);SMALL_RECT area{info.srWindow.Left,y,info.srWindow.Right,y};
        ReadConsoleOutputW(output,cells.data(),{width,1},{0,0},&area);std::wstring line;
        for(const auto& cell:cells)if(!(cell.Attributes&COMMON_LVB_TRAILING_BYTE))line+=cell.Char.UnicodeChar;
        const auto end=line.find_last_not_of(L' ');line.resize(end==line.npos?0:end+1);
        text+=line+L'\n';
    }
    return text;
}
void Resize(SHORT width,SHORT height) {
    CONSOLE_SCREEN_BUFFER_INFO info{};GetConsoleScreenBufferInfo(output,&info);
    SMALL_RECT shrink{0,0,SHORT(std::min<int>(width,info.srWindow.Right-info.srWindow.Left+1)-1),SHORT(std::min<int>(height,info.srWindow.Bottom-info.srWindow.Top+1)-1)};
    Check(SetConsoleWindowInfo(output,TRUE,&shrink)!=FALSE,"shrink viewport");
    Check(SetConsoleScreenBufferSize(output,{width,SHORT(std::max<int>(height,info.dwSize.Y))})!=FALSE,"resize buffer");
    SMALL_RECT view{0,0,SHORT(width-1),SHORT(height-1)};
    Check(SetConsoleWindowInfo(output,TRUE,&view)!=FALSE,"resize viewport");
}
std::wstring Title() {
    CONSOLE_SCREEN_BUFFER_INFO info{};GetConsoleScreenBufferInfo(output,&info);
    std::wstring text(info.dwSize.X,L' ');DWORD read=0;
    ReadConsoleOutputCharacterW(output,text.data(),DWORD(text.size()),{0,SHORT(info.srWindow.Top+2)},&read);return text;
}
void Wait(const std::wstring& text) {
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(8);
    while(Screen().find(text)==std::wstring::npos) {
        if(std::chrono::steady_clock::now()>end){log_file<<"Expected: ";for(auto ch:text)log_file<<char(ch<128?ch:'?');log_file<<"\nScreen: ";for(auto ch:Screen())log_file<<char(ch<128?ch:'?');log_file<<std::endl;Check(false,"expected screen text");}
        Sleep(10);
    }
}
void Key(WORD code,wchar_t text=0,WORD repeats=1) {
    INPUT_RECORD record{};record.EventType=KEY_EVENT;record.Event.KeyEvent.bKeyDown=TRUE;
    record.Event.KeyEvent.wRepeatCount=repeats;record.Event.KeyEvent.wVirtualKeyCode=code;
    record.Event.KeyEvent.wVirtualScanCode=WORD(MapVirtualKeyW(code,MAPVK_VK_TO_VSC));record.Event.KeyEvent.uChar.UnicodeChar=text;
    INPUT_RECORD release=record;release.Event.KeyEvent.bKeyDown=FALSE;release.Event.KeyEvent.wRepeatCount=1;
    INPUT_RECORD pair[]={record,release};DWORD written=0;
    Check(WriteConsoleInputW(input,pair,2,&written)&&written==2,"inject key");
}
void Text(const wchar_t* value){for(auto ch=value;*ch;++ch)Key(0,*ch);}
BOOL WINAPI PaintConsole(HANDLE handle,const CHAR_INFO* cells,COORD size,COORD origin,PSMALL_RECT target) {
    ++paint_calls;
    if(fail_next_paint){fail_next_paint=false;SetLastError(ERROR_INVALID_PARAMETER);return FALSE;}
    if(clip_next_paint){clip_next_paint=false;--target->Right;}
    return WriteConsoleOutputW(handle,cells,size,origin,target);
}
HINSTANCE WINAPI OpenFundPage(HWND,LPCWSTR action,LPCWSTR target,LPCWSTR,LPCWSTR,int) {
    Check(std::wstring(action)==L"open"&&std::wstring(target)==L"https://ko-fi.com/mainkill1","funding URL");
    ++funding_calls;return reinterpret_cast<HINSTANCE>(INT_PTR(33));
}
}
namespace reorganizer {
bool Run(const Options& options,Result& result,std::wstring&) {
    const int call=++calls;
    Progress progress{};progress.result.scanned=2;progress.source=L"long-source-name.flac";progress.action=L"Reading metadata";
    Check(options.progress(progress),"initial callback");
    while(release_stage<call*2-1)Sleep(5);
    progress.phase=Phase::Processing;progress.total=2;progress.completed=1;progress.result.moved=1;
    progress.source=L"a.flac";progress.destination=L"b.flac";progress.action=L"Moving";
    for(;;) {
        if(!options.progress(progress)){result=progress.result;result.cancelled=true;progress.phase=Phase::Complete;progress.result=result;options.progress(progress);return false;}
        if(release_stage>=call*2)break;
        Sleep(5);
    }
    progress.phase=Phase::Complete;progress.completed=2;result=progress.result;options.progress(progress);return true;
}
}
// Keep browser launches inside this fixture; production calls the Windows shell.
#define ShellExecuteW OpenFundPage
#define WriteConsoleOutputW PaintConsole
#include "../native/tooling/reorganizer_console.cpp"
#undef ShellExecuteW
#undef WriteConsoleOutputW
void PaintFrame(reorganizer::Console& console,std::vector<reorganizer::Row> rows) {
    console.BeginFrame();console.Paint(std::move(rows));
}
int wmain(int argc,wchar_t** argv) {
    if(argc!=3)return 2;
    log_file.open(std::filesystem::path(argv[2]));
    Check(GetConsoleWindow()!=nullptr,"run fixture under conhost --headless");
    SetConsoleOutputCP(CP_UTF8);
    input=CreateFileW(L"CONIN$",GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);
    output=CreateConsoleScreenBuffer(GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,CONSOLE_TEXTMODE_BUFFER,nullptr);
    Check(output!=INVALID_HANDLE_VALUE,"offscreen output buffer");
    SetStdHandle(STD_INPUT_HANDLE,input);SetStdHandle(STD_OUTPUT_HANDLE,output);
    SMALL_RECT tiny{0,0,79,19};SetConsoleWindowInfo(output,TRUE,&tiny);
    Check(SetConsoleScreenBufferSize(output,{110,80})!=FALSE,"buffer size");
    SMALL_RECT view{0,0,109,30};Check(SetConsoleWindowInfo(output,TRUE,&view)!=FALSE,"viewport size");
    DWORD original_mode=0;GetConsoleMode(input,&original_mode);CONSOLE_CURSOR_INFO original_cursor{};GetConsoleCursorInfo(output,&original_cursor);
    {
        reorganizer::Console renderer;
        PaintFrame(renderer,{{L"Original frame"}});
        fail_next_paint=true;PaintFrame(renderer,{{L"Updated frame"}});
        PaintFrame(renderer,{{L"Updated frame"}});
        Check(Screen().find(L"Updated frame")!=std::wstring::npos,"retry failed frame instead of caching it");
        bool stable=false;
        for(int attempt=0;attempt<100&&!stable;++attempt) {
            const auto before=paint_calls;PaintFrame(renderer,{{L"Updated frame"}});
            stable=paint_calls==before;if(!stable)Sleep(10);
        }
        Check(stable,"unchanged frame stops redrawing after viewport settles");
        clip_next_paint=true;PaintFrame(renderer,{{L"Clipped frame"}});
        const auto clipped=paint_calls;PaintFrame(renderer,{{L"Clipped frame"}});
        Check(paint_calls==clipped+1,"retry clipped frame");
        const auto frame=paint_calls;PaintFrame(renderer,{{L"First changed row"},{L"Second changed row"}});
        Check(paint_calls==frame+1,"one console write per changed frame");
        CONSOLE_SCREEN_BUFFER_INFO cursor_frame{};GetConsoleScreenBufferInfo(output,&cursor_frame);
        Check(SetConsoleCursorPosition(output,{0,SHORT(cursor_frame.dwSize.Y-1)})!=FALSE,"move cursor outside upcoming viewport");
        Resize(80,12);PaintFrame(renderer,{{L"Cursor stays in the viewport"}});
        GetConsoleScreenBufferInfo(output,&cursor_frame);
        Check(cursor_frame.dwCursorPosition.Y>=cursor_frame.srWindow.Top&&cursor_frame.dwCursorPosition.Y<=cursor_frame.srWindow.Bottom,"keep hidden cursor inside resized viewport");
        renderer.BeginFrame();Resize(110,31);
        const auto stale=paint_calls;renderer.Paint({{L"Stale layout"}});
        Check(paint_calls==stale,"discard layout measured before resize");
        PaintFrame(renderer,{{L"A東京-END"}});
        CHAR_INFO unicode_cells[9]{};SMALL_RECT unicode_area{0,0,8,0};
        Check(ReadConsoleOutputW(output,unicode_cells,{9,1},{0,0},&unicode_area)!=FALSE,"read wide cells");
        Check(unicode_cells[1].Char.UnicodeChar==L'東'&&(unicode_cells[1].Attributes&COMMON_LVB_LEADING_BYTE)&&
            unicode_cells[2].Char.UnicodeChar==L'東'&&(unicode_cells[2].Attributes&COMMON_LVB_TRAILING_BYTE)&&
            unicode_cells[8].Char.UnicodeChar==L'D',"wide glyphs keep following text in correct columns");
        const auto long_path=L"C:\\"+std::wstring(200,L'x')+L"\\Important ending.flac";
        const auto clipped_path=reorganizer::Clip(long_path,64,true);
        Check(clipped_path==L"..."+long_path.substr(long_path.size()-61),"long paths use all available columns for the exact ending");
    }
    PWSTR music=nullptr;Check(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music,0,nullptr,&music)),"music folder");
    for(const auto suffix:{L"\\",L"/Spotify/"}) {
        reorganizer::Options check;check.root=std::wstring(music)+suffix;reorganizer::SetMusicFolder(check);
        Check(check.music_folder&&!check.root.filename().empty(),"known music root with trailing separator");
    }
    CoTaskMemFree(music);
    reorganizer::Options options;options.root=std::filesystem::path(argv[1])/(std::wstring(140,L'L')+L" - unique folder ending");
    std::filesystem::create_directories(options.root);
    std::thread driver([&] {
        Wait(L"Choose a library");Wait(L"Fund my projects");Wait(L"unique folder ending");
        Resize(40,12);Wait(L"Window too small");Key(VK_RETURN);Key(VK_RIGHT);Sleep(150);
        Check(calls==0&&funding_calls==0,"small window cannot activate hidden controls");
        Resize(80,25);Wait(L"Choose a library");Wait(L"Fund my projects");
        const std::wstring label=L" > Library folder: ";
        const auto tail_columns=80-label.size()-3;
        const auto expected_path=label+L"..."+options.root.native().substr(options.root.native().size()-tail_columns);
        Wait(expected_path+L"\n");
        Check(Screen().find(L"Fund my projects")<Screen().find(L"Exit"),"funding entry above Exit");
        Key(VK_UP);Key(VK_UP);Wait(L"> Fund my projects");Key(VK_RETURN);
        const auto funding_deadline=std::chrono::steady_clock::now()+std::chrono::seconds(8);
        while(!funding_calls&&std::chrono::steady_clock::now()<funding_deadline)Sleep(10);
        Check(funding_calls==1&&calls==0,"funding opens URL without starting job");
        Key(VK_DOWN);Key(VK_DOWN); // wrap back to library folder
        Key(VK_RETURN);Wait(L"Choose library folder");
        Key(VK_DOWN,0,2);Key(VK_RETURN);Wait(L"Library folder");
        Key(VK_HOME);Key(VK_DELETE,0,1024);Text(L"\"Z:\\floggfy-missing\"");Key(VK_RETURN);Wait(L"Choose an existing library folder.");
        Key(VK_ESCAPE);Wait(L"Choose library folder");Key(VK_ESCAPE);Wait(L"Choose a library");
        Key(VK_DOWN);Key(VK_RETURN);Wait(L"Choose music layout");
        const wchar_t* examples[]={L"Music\\Artists\\Artist\\Album\\Title.flac",L"Artist\\Album\\Title.flac",L"Example: Title.flac",L"Artist - Title.flac",L"Artist\\2024 - Album\\03 - Title.flac"};
        const wchar_t* explanations[]={L"Category folders",L"without a category folder",L"named by title",L"named Artist - Title",L"metadata tokens"};
        for(int i=0;i<5;++i){Wait(examples[i]);Wait(explanations[i]);if(i<4)Key(VK_DOWN);}
        Key(VK_RIGHT);Wait(L"Template: ");Key(VK_DOWN);Key(VK_RETURN);Wait(L"Custom music path template");
        Text(L"{Bogus}");Key(VK_RETURN);Wait(L"Invalid template");
        Key(VK_HOME);Key(VK_DELETE,0,1024);
        Text(L"Long Folder Name/Long Folder Name/Long Folder Name/Long Folder Name/Long Folder Name/{Title}-VISIBLE");Wait(L"-VISIBLE|");
        Key(VK_HOME);Key(VK_DELETE,0,1024);Text(L"X\U0001f3b5{Title}");
        Key(VK_HOME);Key(VK_RIGHT);Key(VK_DELETE);Wait(L"X|{Title}");
        Text(L"\U0001f3b5");Key(VK_LEFT);Wait(L"X|\U0001f3b5{Title}");
        Key(VK_RIGHT);Key(VK_BACK);Wait(L"X|{Title}");
        Key(VK_HOME);Key(VK_DELETE,0,1024);Text(L"{Artist}/{Title}");Key(VK_RETURN);Wait(L"Template: {Artist}/{Title}");
        Key(VK_DOWN);Key(VK_RIGHT);Wait(L"Track numbers: On");Key(VK_LEFT);Wait(L"Track numbers: Off");
        Key(VK_UP);Key(VK_UP); // layout
        for(int i=3;i>=0;--i){Key(VK_LEFT);Wait(std::wstring(L"Layout: ")+std::to_wstring(i));}
        Key(VK_RIGHT);Wait(L"Layout: 1");Key(VK_LEFT);Wait(L"Layout: 0");
        Key(VK_DOWN);Key(VK_DOWN);Key(VK_RETURN);Wait(L"PREVIEW  |  Scanning");Wait(L"long-source-name.flac");
        Resize(40,12);Wait(L"Window too small");Resize(100,31);Wait(L"PREVIEW  |  Scanning");Wait(L"long-source-name.flac");
        release_stage=1;Wait(L"PREVIEW  |  Processing");Wait(L"From:   a.flac");
        Check(Screen().find(L"long-source-name.flac")==std::wstring::npos,"shorter row removes old suffix");
        for(const auto size:{COORD{80,25},COORD{112,34},COORD{64,24},COORD{95,28}}) {
            Resize(size.X,size.Y);Wait(L"PREVIEW  |  Processing");Wait(L"Recordings scanned");Wait(L"From:   a.flac");
            Check(Screen().find(L"Reading metadata")==std::wstring::npos,"resize removes old action text");
        }
        release_stage=2;Wait(L"PREVIEW  |  Complete");
        const auto completed_title=Title();Sleep(1200);
        Check(Title()==completed_title,"completed timer stays frozen");
        Key(VK_RETURN);Wait(L"Choose a library");
        Key(VK_RETURN);Wait(L"PREVIEW  |  Scanning");release_stage=3;Wait(L"PREVIEW  |  Processing");Key(VK_ESCAPE);Wait(L"PREVIEW  |  Stopped");
        Key(VK_LEFT);Wait(L"Choose a library");
        Key(VK_DOWN);Key(VK_RIGHT);Wait(L"Confirm reorganization");Key(VK_ESCAPE);Wait(L"Choose a library");
        Check(calls==2,"cancel confirmation does not run");
        Key(VK_RETURN);Wait(L"Confirm reorganization");Key(VK_RIGHT);Key(VK_RETURN);Wait(L"REORGANIZE  |  Scanning");
        release_stage=5;Wait(L"REORGANIZE  |  Processing");release_stage=6;Wait(L"REORGANIZE  |  Complete");Key(VK_ESCAPE);Wait(L"Choose a library");Key(VK_ESCAPE);
    });
    const int status=reorganizer::RunInteractive(options);driver.join();
    Check(status==0&&calls==3,"menu result");
    DWORD restored=0;GetConsoleMode(input,&restored);Check(restored==original_mode,"restore input mode");
    CONSOLE_CURSOR_INFO cursor{};GetConsoleCursorInfo(output,&cursor);Check(cursor.bVisible==original_cursor.bVisible,"restore cursor");
    log_file<<"PASS: layout menus/examples, custom validation, arrows, confirmation, resizes, failed/clipped frame retries, long paths, Unicode editing/cells, live rows, frozen completion timer, funding link, cancellation, console restoration"<<std::endl;
    FreeConsole();return 0;
}
