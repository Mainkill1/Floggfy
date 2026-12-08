#include "reorganizer_console.h"
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <vector>

namespace reorganizer {
namespace {
namespace fs=std::filesystem;
using Clock=std::chrono::steady_clock;
constexpr const wchar_t* names[]={L"0  Organized",L"1  Artist / Album",L"2  Flat titles",L"3  Flat artist - title",L"4  Custom template"};
constexpr const wchar_t* explanations[]={
    L"Category folders for artists, compilations, soundtracks and various artists.",
    L"Artist folders containing album folders, without a category folder.",
    L"All music in one folder, named by title.",
    L"All music in one folder, named Artist - Title.",
    L"Build folders and filenames from metadata tokens."};
struct Row {
    std::wstring text;
    bool selected=false;
    std::wstring path{};
    bool operator==(const Row& other)const{return text==other.text&&selected==other.selected;}
};
bool HighSurrogate(wchar_t ch){return ch>=0xd800&&ch<=0xdbff;}
bool LowSurrogate(wchar_t ch){return ch>=0xdc00&&ch<=0xdfff;}
size_t NextCharacter(const std::wstring& text,size_t at) {
    return at>=text.size()?text.size():at+((HighSurrogate(text[at])&&at+1<text.size()&&LowSurrogate(text[at+1]))?2:1);
}
size_t PreviousCharacter(const std::wstring& text,size_t at) {
    if(!at)return 0;
    --at;return at&&LowSurrogate(text[at])&&HighSurrogate(text[at-1])?at-1:at;
}
int Columns(wchar_t ch) {
    // BMP East Asian wide/fullwidth glyphs occupy two console cells. UTF-16
    // surrogate pairs already occupy two cells through their two code units.
    return ch>=0x1100&&(ch<=0x115f||ch==0x2329||ch==0x232a||
        (ch>=0x2e80&&ch<=0xa4cf&&ch!=0x303f)||(ch>=0xac00&&ch<=0xd7a3)||
        (ch>=0xf900&&ch<=0xfaff)||(ch>=0xfe10&&ch<=0xfe19)||
        (ch>=0xfe30&&ch<=0xfe6f)||(ch>=0xff01&&ch<=0xff60)||(ch>=0xffe0&&ch<=0xffe6))?2:1;
}
size_t Columns(const std::wstring& text,size_t first,size_t last) {
    size_t columns=0;for(size_t i=first;i<last;++i)columns+=Columns(text[i]);return columns;
}
std::wstring Clip(std::wstring text,size_t width,bool keep_end) {
    for(auto& ch:text)if(ch<32||ch==127)ch=L' ';
    if(Columns(text,0,text.size())<=width)return text;
    if(width<4)return std::wstring(width,L'.');
    const size_t left_budget=keep_end?0:width-3,right_budget=keep_end?width-3:0;
    size_t left=0,right=text.size(),used=0;
    while(left<text.size()) {
        const auto next=NextCharacter(text,left),columns=Columns(text,left,next);
        if(used+columns>left_budget)break;
        used+=columns;left=next;
    }
    used=0;
    while(right>left) {
        const auto previous=PreviousCharacter(text,right),columns=Columns(text,previous,right);
        if(used+columns>right_budget)break;
        used+=columns;right=previous;
    }
    return text.substr(0,left)+L"..."+text.substr(right);
}
bool SameRect(const SMALL_RECT& a,const SMALL_RECT& b) {
    return a.Left==b.Left&&a.Top==b.Top&&a.Right==b.Right&&a.Bottom==b.Bottom;
}
// The UI thread owns all output. Submit each changed region in one write, and
// cache it only when the entire region was accepted at the same viewport size.
class Console {
    HANDLE input_=GetStdHandle(STD_INPUT_HANDLE),output_=GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode_=0;
    CONSOLE_CURSOR_INFO cursor_{};
    CONSOLE_SCREEN_BUFFER_INFO original_{};
    SMALL_RECT window_{};
    std::vector<Row> previous_;
    int width_=80,height_=25;
    KEY_EVENT_RECORD repeated_{};
    WORD repeats_=0;
    bool displayed_=false;
    void Invalidate(){previous_.clear();displayed_=false;}
    bool TooSmall()const{return width_<64||height_<24;}
    KEY_EVENT_RECORD Accept(KEY_EVENT_RECORD key) {
        if(key.wVirtualKeyCode=='C'&&(key.dwControlKeyState&(LEFT_CTRL_PRESSED|RIGHT_CTRL_PRESSED)))key.wVirtualKeyCode=VK_ESCAPE;
        if(key.wVirtualKeyCode==VK_ESCAPE)return key;
        CONSOLE_SCREEN_BUFFER_INFO current{};
        if(!GetConsoleScreenBufferInfo(output_,&current)||!SameRect(current.srWindow,window_))Invalidate();
        if(!displayed_||TooSmall()){repeats_=0;return {};}
        return key;
    }
public:
    bool ready=false;
    Console() {
        ready=GetConsoleMode(input_,&mode_)&&GetConsoleScreenBufferInfo(output_,&original_)&&GetConsoleCursorInfo(output_,&cursor_);
        if(!ready)return;
        window_=original_.srWindow;width_=window_.Right-window_.Left+1;height_=window_.Bottom-window_.Top+1;
        SetConsoleMode(input_,(mode_|ENABLE_EXTENDED_FLAGS|ENABLE_WINDOW_INPUT)&~(ENABLE_QUICK_EDIT_MODE|ENABLE_LINE_INPUT|ENABLE_ECHO_INPUT|ENABLE_PROCESSED_INPUT));
        auto hidden=cursor_;hidden.bVisible=FALSE;SetConsoleCursorInfo(output_,&hidden);
    }
    ~Console() {
        if(!ready)return;
        SetConsoleMode(input_,mode_);SetConsoleCursorInfo(output_,&cursor_);
        SetConsoleTextAttribute(output_,original_.wAttributes);
        CONSOLE_SCREEN_BUFFER_INFO current{};
        if(GetConsoleScreenBufferInfo(output_,&current))SetConsoleCursorPosition(output_,{current.srWindow.Left,current.srWindow.Bottom});
    }
    int Height()const{return height_;}
    int Width()const{return width_;}
    void BeginFrame() {
        CONSOLE_SCREEN_BUFFER_INFO current{};
        if(!GetConsoleScreenBufferInfo(output_,&current)){Invalidate();return;}
        if(!SameRect(current.srWindow,window_))Invalidate();
        window_=current.srWindow;width_=window_.Right-window_.Left+1;height_=window_.Bottom-window_.Top+1;
    }
    void Paint(std::vector<Row> rows,const std::wstring& help=L"") {
        CONSOLE_SCREEN_BUFFER_INFO current{};
        // Rows, scrolling and editing all use BeginFrame's size. Discard the
        // layout if the console changed underneath it; rebuild on the next tick.
        if(width_<=0||height_<=0||!GetConsoleScreenBufferInfo(output_,&current)||!SameRect(current.srWindow,window_)){Invalidate();return;}
        if(current.dwCursorPosition.X<window_.Left||current.dwCursorPosition.X>window_.Right||
           current.dwCursorPosition.Y<window_.Top||current.dwCursorPosition.Y>window_.Bottom)
            SetConsoleCursorPosition(output_,{window_.Left,window_.Top});
        if(TooSmall())rows={{L"Floggfy Reorganizer"},{L""},{L"Window too small"},{L"Resize to at least 64 x 24."},{L"Esc goes back / stops safely."}};
        else if(!help.empty()){rows.resize(height_-1);rows.push_back({L"  "+help});}
        rows.resize(height_);
        int first=height_,last=0;
        for(int y=0;y<height_;++y) {
            auto& row=rows[y];row.text=Clip(std::move(row.text),width_,false);
            if(!row.path.empty())row.text+=Clip(std::move(row.path),width_-Columns(row.text,0,row.text.size()),true);
            if(size_t(y)>=previous_.size()||!(row==previous_[y])){first=std::min(first,y);last=y;}
        }
        if(first==height_)return;
        std::vector<CHAR_INFO> cells(size_t(width_)*(last-first+1));
        for(int y=first;y<=last;++y) {
            const auto& row=rows[y];
            const WORD color=row.selected?WORD(BACKGROUND_BLUE|FOREGROUND_RED|FOREGROUND_GREEN|FOREGROUND_BLUE|FOREGROUND_INTENSITY):original_.wAttributes;
            auto* line=cells.data()+size_t(y-first)*width_;
            for(int x=0;x<width_;++x){line[x].Char.UnicodeChar=L' ';line[x].Attributes=color;}
            size_t x=0;
            for(const auto ch:row.text) {
                line[x].Char.UnicodeChar=ch;
                if(Columns(ch)==2){line[x++].Attributes=color|COMMON_LVB_LEADING_BYTE;line[x].Char.UnicodeChar=ch;line[x].Attributes=color|COMMON_LVB_TRAILING_BYTE;}
                ++x;
            }
        }
        const SMALL_RECT target{window_.Left,SHORT(window_.Top+first),window_.Right,SHORT(window_.Top+last)};
        auto written=target;
        if(!WriteConsoleOutputW(output_,cells.data(),{SHORT(width_),SHORT(last-first+1)},{0,0},&written)||!SameRect(written,target)||
           !GetConsoleScreenBufferInfo(output_,&current)||!SameRect(current.srWindow,window_)){Invalidate();return;}
        previous_=std::move(rows);displayed_=true;
    }
    KEY_EVENT_RECORD Key(DWORD timeout=100) {
        if(repeats_){--repeats_;return Accept(repeated_);}
        const auto start=Clock::now();
        while(WaitForSingleObject(input_,timeout)==WAIT_OBJECT_0) {
            INPUT_RECORD record{};DWORD count=0;
            if(!ReadConsoleInputW(input_,&record,1,&count))return {};
            if(record.EventType==WINDOW_BUFFER_SIZE_EVENT){Invalidate();return {};}
            if(record.EventType==KEY_EVENT&&record.Event.KeyEvent.bKeyDown) {
                auto key=Accept(record.Event.KeyEvent);
                repeated_=key;repeats_=key.wRepeatCount?WORD(key.wRepeatCount-1):0;
                return key;
            }
            if(Clock::now()-start>=std::chrono::milliseconds(timeout))break;
        }
        return {};
    }
};
std::vector<Row> Page(const std::wstring& title) {
    return {{L"  FLOGGFY REORGANIZER  |  1.5.1"},{L""},{L"  "+title},{L""}};
}
void Footer(Console& console,std::vector<Row>& rows,const std::wstring& help) {
    console.Paint(std::move(rows),help);
}
std::wstring Example(const Options& options) {
    history::Catalog item;item.artist=item.folder_artist=L"Artist";item.album=L"Album";item.title=L"Title";
    item.year=2024;item.track=3;item.disc=1;item.music_layout=options.layout;item.path_template=options.path_template;
    const auto path=history::OutputPath(options.root.native(),item,L".flac",options.music_folder,options.track_numbers);
    const auto relative=fs::path(path).lexically_relative(options.root);
    return relative.empty()?path:relative.native();
}
bool Edit(Console& console,const std::wstring& title,std::wstring& value,bool path) {
    auto text=value;size_t position=text.size();std::wstring warning;wchar_t pending_high=0;
    for(;;) {
        console.BeginFrame();
        const size_t visible=std::max(1,console.Width()-6);size_t first=position,last=position,used=1;
        while(first) {
            const auto previous=PreviousCharacter(text,first),columns=Columns(text,previous,first);
            if(used+columns>visible)break;
            used+=columns;first=previous;
        }
        while(last<text.size()) {
            const auto next=NextCharacter(text,last),columns=Columns(text,last,next);
            if(used+columns>visible)break;
            used+=columns;last=next;
        }
        auto line=text.substr(first,position-first)+L"|"+text.substr(position,last-position);
        auto rows=Page(title);rows.push_back({(first?L"< ":L"  ")+line});
        if(!path) {
            rows.push_back({L""});rows.push_back({L"  Tokens: {AlbumArtist} {Artist} {Album} {Title}"});
            rows.push_back({L"          {Year} {TrackNumber} {DiscNumber}"});
            rows.push_back({L"  Use / or \\ for folders. The final component is the filename."});
        }
        rows.push_back({L"  "+warning});Footer(console,rows,L"Enter save  |  Esc cancel  |  Left/Right move cursor");
        const auto key=console.Key();
        if(!key.wVirtualKeyCode&&!key.uChar.UnicodeChar)continue;
        const auto high=pending_high;pending_high=0;
        switch(key.wVirtualKeyCode) {
        case VK_ESCAPE:return false;
        case VK_RETURN: {
            auto candidate=text;
            if(path&&candidate.size()>1&&candidate.front()==L'"'&&candidate.back()==L'"')candidate=candidate.substr(1,candidate.size()-2);
            if(path){std::replace(candidate.begin(),candidate.end(),L'/',L'\\');std::error_code ec;if(!fs::is_directory(candidate,ec)){warning=L"Choose an existing library folder.";break;}}
            else if(candidate.empty()||!history::ValidMusicPathTemplate(candidate)){warning=L"Invalid template. Use the supported tokens and relative folders.";break;}
            value=candidate;return true;
        }
        case VK_LEFT:position=PreviousCharacter(text,position);break;
        case VK_RIGHT:position=NextCharacter(text,position);break;
        case VK_HOME:position=0;break;
        case VK_END:position=text.size();break;
        case VK_BACK:if(position){const auto previous=PreviousCharacter(text,position);text.erase(previous,position-previous);position=previous;}break;
        case VK_DELETE:text.erase(position,NextCharacter(text,position)-position);break;
        default: {
            const auto ch=key.uChar.UnicodeChar;
            if(HighSurrogate(ch))pending_high=ch;
            else if(LowSurrogate(ch)){if(high&&text.size()+2<=1024){text.insert(position,std::wstring{high,ch});position+=2;warning.clear();}}
            else if(ch>=32&&text.size()<1024){text.insert(position++,1,ch);warning.clear();}
            break;
        }
        }
    }
}
bool Folder(Console& console,fs::path& root) {
    auto folder=root;fs::path listed;std::vector<fs::path> children;size_t selected=0;
    for(;;) {
        console.BeginFrame();
        std::error_code ec;
        if(folder!=listed) {
            children.clear();listed=folder;
            for(fs::directory_iterator it(folder,fs::directory_options::skip_permission_denied,ec),end;it!=end&&!ec;it.increment(ec)) {
                const auto attr=GetFileAttributesW(it->path().c_str());
                if(attr!=INVALID_FILE_ATTRIBUTES&&(attr&FILE_ATTRIBUTE_DIRECTORY)&&!(attr&FILE_ATTRIBUTE_REPARSE_POINT))children.push_back(it->path());
            }
            std::sort(children.begin(),children.end(),[](const fs::path& a,const fs::path& b){return _wcsicmp(a.c_str(),b.c_str())<0;});
        }
        selected=std::min(selected,children.size()+3);
        const size_t visible=std::max(1,console.Height()-8),first=selected>=visible?selected-visible+1:0;
        auto rows=Page(L"Choose library folder");rows.push_back({L"  ",false,folder.native()});rows.push_back({L""});
        for(size_t i=first;i<std::min(children.size()+4,first+visible);++i) {
            std::wstring label=i==0?L"Use this folder":i==1?L"..  Parent folder":i==2?L"Enter a folder path...":i==3?L"Switch drive...":children[i-4].filename().native()+L"\\";
            rows.push_back({i>=4?(i==selected?L" > ":L"   "):(i==selected?L" > ":L"   ")+label,i==selected,i>=4?label:L""});
        }
        Footer(console,rows,L"Up/Down select | Enter/Right open | Left parent | Esc back");
        const auto key=console.Key();
        if(key.wVirtualKeyCode==VK_ESCAPE)return false;
        if(key.wVirtualKeyCode==VK_UP&&selected)--selected;
        if(key.wVirtualKeyCode==VK_DOWN&&selected<children.size()+3)++selected;
        if(key.wVirtualKeyCode==VK_LEFT||((key.wVirtualKeyCode==VK_RETURN||key.wVirtualKeyCode==VK_RIGHT)&&selected==1)) {
            folder=folder.parent_path();selected=0;
        } else if(key.wVirtualKeyCode==VK_RETURN||key.wVirtualKeyCode==VK_RIGHT) {
            if(selected==0){if(fs::is_directory(folder,ec)){root=folder;return true;}}
            else if(selected==2){auto text=folder.native();if(Edit(console,L"Library folder",text,true)){folder=fs::path(text).lexically_normal();selected=0;}}
            else if(selected==3) {
                wchar_t drives[512]{};GetLogicalDriveStringsW(511,drives);std::vector<fs::path> choices;
                for(auto p=drives;*p;p+=wcslen(p)+1)choices.emplace_back(p);
                size_t drive=0;
                while(!choices.empty()) {
                    console.BeginFrame();
                    auto list=Page(L"Choose drive (enter a path for a network share)");
                    const size_t visible=std::max(1,console.Height()-6),first=drive>=visible?drive-visible+1:0;
                    for(size_t i=first;i<std::min(choices.size(),first+visible);++i)list.push_back({L"  "+choices[i].native(),i==drive});
                    Footer(console,list,L"Up/Down select | Enter/Right open | Left/Esc back");const auto next=console.Key();
                    if(next.wVirtualKeyCode==VK_ESCAPE||next.wVirtualKeyCode==VK_LEFT)break;
                    if(next.wVirtualKeyCode==VK_UP&&drive)--drive;
                    if(next.wVirtualKeyCode==VK_DOWN&&drive+1<choices.size())++drive;
                    if(next.wVirtualKeyCode==VK_RETURN||next.wVirtualKeyCode==VK_RIGHT){folder=choices[drive];selected=0;break;}
                }
            } else if(selected>=4){folder=children[selected-4];selected=0;}
        }
    }
}
void Layout(Console& console,Options& options) {
    auto candidate=options;int selected=int(options.layout);
    for(;;) {
        console.BeginFrame();
        candidate.layout=history::MusicLayout(selected);auto rows=Page(L"Choose music layout");
        for(int i=0;i<5;++i)rows.push_back({std::wstring(i==selected?L" > ":L"   ")+names[i],i==selected});
        rows.push_back({L""});rows.push_back({L"  "+std::wstring(explanations[selected])});rows.push_back({L"  Example: ",false,Example(candidate)});
        rows.push_back({L""});rows.push_back({L"  Podcasts and other media keep their category folders."});
        Footer(console,rows,L"Up/Down select | Enter/Right apply | Left/Esc back");
        const auto key=console.Key();
        if(key.wVirtualKeyCode==VK_ESCAPE||key.wVirtualKeyCode==VK_LEFT)return;
        if(key.wVirtualKeyCode==VK_UP)selected=(selected+4)%5;
        if(key.wVirtualKeyCode==VK_DOWN)selected=(selected+1)%5;
        if(key.wVirtualKeyCode==VK_RETURN||key.wVirtualKeyCode==VK_RIGHT){options.layout=candidate.layout;return;}
    }
}
bool Confirm(Console& console,const Options& options) {
    bool apply=false;
    for(;;) {
        console.BeginFrame();
        auto rows=Page(L"Confirm reorganization");rows.push_back({L"  Library: ",false,options.root.native()});
        rows.push_back({L"  Layout:  "+std::wstring(names[int(options.layout)])});rows.push_back({L"  Example: ",false,Example(options)});
        rows.push_back({L""});rows.push_back({L"  Close Spotify before applying changes."});
        rows.push_back({L"  Matching copies keep the better complete recording."});
        rows.push_back({L"  Lower-quality matching copies are removed after validation."});
        rows.push_back({L"  Different songs go to Reorganizer Duplicates."});rows.push_back({L"  Playlist and Saved database paths are repaired."});
        rows.push_back({L""});rows.push_back({L"  Back",!apply});rows.push_back({L"  Reorganize now",apply});
        Footer(console,rows,L"Arrows select | Enter confirm | Esc back");
        const auto key=console.Key();
        if(key.wVirtualKeyCode==VK_ESCAPE)return false;
        if(key.wVirtualKeyCode==VK_LEFT||key.wVirtualKeyCode==VK_UP)apply=false;
        if(key.wVirtualKeyCode==VK_RIGHT||key.wVirtualKeyCode==VK_DOWN)apply=true;
        if(key.wVirtualKeyCode==VK_RETURN)return apply;
    }
}
int Process(Console& console,Options options) {
    std::mutex mutex;Progress progress{};std::atomic<bool> stop{false},done{false};
    Result result;std::wstring error;bool success=false;
    options.progress=[&](const Progress& update){std::lock_guard<std::mutex> lock(mutex);progress=update;return !stop.load();};
    const auto start=Clock::now();
    auto finished_at=start;
    std::thread worker([&]{try{success=Run(options,result,error);}catch(...){error=L"Reorganization failed unexpectedly. Keep the pending journal and run the tool again to repair completed moves.";}finished_at=Clock::now();done=true;});
    bool finished=false;
    while(!finished) {
        console.BeginFrame();
        const bool completed=done.load();Progress snapshot;{std::lock_guard<std::mutex> lock(mutex);snapshot=progress;}
        if(completed)snapshot.result=result;
        const auto seconds=std::chrono::duration_cast<std::chrono::seconds>((completed?finished_at:Clock::now())-start).count();
        const std::wstring phase=completed?(result.cancelled?L"Stopped":success?L"Complete":L"Finished with errors"):
            stop?L"Stopping safely...":snapshot.phase==Phase::Scanning?L"Scanning":snapshot.phase==Phase::Repairing?L"Repairing playlist / database paths":L"Processing";
        auto rows=Page((options.preview?L"PREVIEW  |  ":L"REORGANIZE  |  ")+phase+L"  |  "+std::to_wstring(seconds)+L"s");
        rows.push_back({L"  Library: ",false,options.root.native()});rows.push_back({L"  Layout:  "+std::wstring(names[int(options.layout)])});rows.push_back({L""});
        rows.push_back({L"  Measure                       Count"});rows.push_back({L"  -----------------------------------"});
        const auto metric=[&](const wchar_t* label,size_t value){std::wstring line=L"  ";line+=label;line.resize(32,L' ');line+=std::to_wstring(value);rows.push_back({line});};
        metric(L"Recordings scanned",snapshot.result.scanned);
        rows.push_back({L"  Recordings processed          "+std::to_wstring(snapshot.completed)+L" / "+std::to_wstring(snapshot.total)});
        metric(options.preview?L"Moves proposed":L"Moved",snapshot.result.moved);
        metric(options.preview?L"Copies to consolidate":L"Copies consolidated",snapshot.result.consolidated);
        metric(L"Conflicting identities",snapshot.result.conflicts);metric(L"Different quality kept",snapshot.result.preserved);metric(L"Failures",snapshot.result.failed);
        rows.push_back({L""});rows.push_back({L"  Action: "+snapshot.action});rows.push_back({L"  From:   ",false,snapshot.source.native()});rows.push_back({L"  To:     ",false,snapshot.destination.native()});
        if(!snapshot.result.last_failed.empty())rows.push_back({L"  Last failed: ",false,snapshot.result.last_failed.native()});
        if(completed&&!error.empty())rows.push_back({L"  "+error});
        Footer(console,rows,completed?L"Enter / Left / Esc return to menu":stop?L"Finishing the current operation and repairing completed moves...":L"Esc stop safely after the current operation");
        const auto key=console.Key(100);
        if(completed&&(key.wVirtualKeyCode==VK_RETURN||key.wVirtualKeyCode==VK_ESCAPE||key.wVirtualKeyCode==VK_LEFT))finished=true;
        else if(!completed&&key.wVirtualKeyCode==VK_ESCAPE)stop=true;
    }
    worker.join();return success?0:1;
}
}
void SetMusicFolder(Options& options) {
    std::error_code ec;auto root=fs::absolute(options.root,ec).lexically_normal();
    while(root.has_relative_path()&&root.filename().empty())root=root.parent_path();
    if(!ec)options.root=root.make_preferred();
    PWSTR music=nullptr;options.music_folder=false;
    if(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music,0,nullptr,&music))) {
        options.music_folder=!ec&&(_wcsicmp(root.c_str(),music)==0||_wcsicmp(root.c_str(),(std::wstring(music)+L"\\Spotify").c_str())==0);
        CoTaskMemFree(music);
    }
}
int RunInteractive(Options options) {
    Console console;if(!console.ready)return -1;
    if(options.root.empty()) {
        PWSTR music=nullptr;
        if(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music,0,nullptr,&music))){options.root=music;CoTaskMemFree(music);}
        else options.root=fs::current_path();
        std::error_code ec;if(fs::is_directory(options.root/L"Spotify",ec))options.root/=L"Spotify";
    }
    SetMusicFolder(options);
    if(options.path_template.empty())options.path_template=history::kDefaultMusicPathTemplate;
    size_t selected=0;int status=0;std::wstring notice;
    for(;;) {
        console.BeginFrame();
        const bool custom=options.layout==history::MusicLayout::Custom;
        auto rows=Page(L"Choose a library, review the layout, then preview or reorganize.");
        std::vector<Row> items={{L"Library folder: ",false,options.root.native()},{L"Layout: "+std::wstring(names[int(options.layout)])}};
        if(custom)items.push_back({L"Template: ",false,options.path_template});
        items.push_back({std::wstring(L"Track numbers: ")+(options.track_numbers?L"On":L"Off")});items.push_back({L"Preview changes"});items.push_back({L"Reorganize library"});items.push_back({L"Fund my projects"});items.push_back({L"Exit"});
        selected=std::min(selected,items.size()-1);
        for(size_t i=0;i<items.size();++i) {
            auto row=items[i];row.selected=i==selected;row.text=(row.selected?L" > ":L"   ")+row.text;rows.push_back(std::move(row));
        }
        rows.push_back({L""});rows.push_back({L"  "+std::wstring(explanations[int(options.layout)])});rows.push_back({L"  Example: ",false,Example(options)});
        rows.push_back({L""});rows.push_back({L"  Preview reports planned changes without modifying the library."});
        if(!notice.empty())rows.push_back({L"  "+notice});
        Footer(console,rows,L"Up/Down select | Enter open | Left/Right adjust | Esc exit");
        const auto key=console.Key();const auto code=key.wVirtualKeyCode;
        if(code==VK_ESCAPE)return status;
        if(code==VK_UP){selected=(selected+items.size()-1)%items.size();continue;}
        if(code==VK_DOWN){selected=(selected+1)%items.size();continue;}
        if(code!=VK_RETURN&&code!=VK_LEFT&&code!=VK_RIGHT)continue;
        const size_t adjusted=selected-(custom&&selected>=3?1:0);
        if(selected==0){if(code!=VK_LEFT&&Folder(console,options.root))SetMusicFolder(options);}
        else if(selected==1) {
            if(code==VK_RETURN)Layout(console,options);
            else options.layout=history::MusicLayout((int(options.layout)+(code==VK_LEFT?4:1))%5);
        }else if(custom&&selected==2){if(code!=VK_LEFT)Edit(console,L"Custom music path template",options.path_template,false);}
        else if(adjusted==2){options.track_numbers=code==VK_LEFT?false:code==VK_RIGHT?true:!options.track_numbers;}
        else if(code!=VK_LEFT) {
            if(adjusted==6)return status;
            if(adjusted==5) {
                notice=reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr,L"open",L"https://ko-fi.com/mainkill1",nullptr,nullptr,SW_SHOWNORMAL))<=32?
                    L"Could not open browser: https://ko-fi.com/mainkill1":L"";
                continue;
            }
            options.preview=adjusted==3;
            if(options.preview||Confirm(console,options))status=Process(console,options);
        }
    }
}
}
