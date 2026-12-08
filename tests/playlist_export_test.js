"use strict";
const assert = require("node:assert/strict");
const fs = require("node:fs");
const vm = require("node:vm");
const test = require("node:test");
const source = fs.readFileSync(require.resolve("../native/ui/playlist_export.js"), "utf8");
const uri = "spotify:playlist:" + "P".repeat(22);
const track = n => ({uri: "spotify:track:" + n.repeat(22), name: "Song " + n,
    artists: [{name: "Artist"}], album: {name: "Album", artists: [{name: "Album Artist"}]},
    trackNumber: 3, discNumber: 1, duration: {milliseconds: 123456}});
function fixture(items = [track("A"), track("B"), track("A")], clock = Date) {
    const messages = [], calls = [];
    const state = {context: {uri}, item: items[0]};
    const api = {getMetadata: async () => ({name: "Night / café"}),
        async getContents(id, options) {
            calls.push([id, options]);
            return {offset: options.offset, totalLength: items.length,
                items: items.slice(options.offset, options.offset + options.limit)};
        }};
    const window = {__floggfyMarkedCurrentPlayer: () => ({getState: () => state}),
        Spicetify: {Platform: {PlaylistAPI: api}}};
    vm.runInNewContext(source, {window, console: {log: line => messages.push(line)}, setTimeout, clearTimeout, Date: clock});
    return {window, state, api, calls, messages};
}
test("exports complete playlist order, duplicate occurrences and Unicode metadata", async () => {
    const f = fixture();
    await f.window.__floggfyExportPlayingPlaylist(1);
    const text = f.messages.join("\n");
    assert.match(text, /1\|begin\|spotify:playlist:P{22}\|Night%20%2F%20caf%C3%A9\|3/);
    assert.match(text, /1\|item\|0\|spotify:track:A{22}\|Song%20A\|Artist\|Album\|Album%20Artist\|3\|1\|123/);
    assert.match(text, /1\|item\|2\|spotify:track:A{22}/);
    assert.match(text, /1\|end/);
    assert.equal(f.calls[0][0], uri);
    assert.equal(f.calls[0][1].offset, 0);
});
test("retains unavailable-track identity and reports availability separately from disk policy",async()=>{
    const available=track("A"),unavailable=track("B");
    available.isPlayable=true;unavailable.isPlayable=false;
    const f=fixture([available,unavailable]);
    await f.window.__floggfyExportPlayingPlaylist(12);
    const text=f.messages.join("\n");
    assert.match(text,/12\|begin\|.*\|2/);
    assert.match(text,/12\|item\|0\|[^\n]*\|0\|1(?:\n|$)/);
    assert.match(text,/12\|item\|1\|spotify:track:B{22}\|[^\n]*\|0\|0(?:\n|$)/);
});
test("loads all pages and suppresses repeated polling of the same request", async () => {
    const f = fixture(Array.from({length: 503}, () => track("A")));
    await f.window.__floggfyExportPlayingPlaylist(2);
    assert.ok(f.calls.length >= 3);
    assert.match(f.messages.join("\n"), /2\|item\|502\|/);
    const calls = f.calls.length;
    await f.window.__floggfyExportPlayingPlaylist(2);
    assert.equal(f.calls.length, calls);
});
test("rejects an incomplete page and a changing playback context", async () => {
    for (const change of [false, true]) {
        const f = fixture();
        f.api.getContents = async () => {
            if (change) f.state.context.uri = "spotify:album:" + "X".repeat(22);
            return {offset: 0, totalLength: 3, items: [track("A")]};
        };
        await f.window.__floggfyExportPlayingPlaylist(3);
        assert.match(f.messages.join("\n"), /3\|error\|/);
        assert.doesNotMatch(f.messages.join("\n"), /3\|end/);
    }
});
test("non-playlist contexts do not fetch or export the visible page", async () => {
    const f = fixture(); f.state.context.uri = "spotify:album:" + "X".repeat(22);
    await f.window.__floggfyExportPlayingPlaylist(4);
    assert.equal(f.calls.length, 0);
    assert.match(f.messages.join("\n"), /4\|error\|/);
});
test("discovers native playlist services without Spicetify and escapes protocol separators", async () => {
    const item = track("A"); item.name = "line\nwith|separators";
    const f = fixture([item]); delete f.window.Spicetify;
    f.window.__floggfyPlaylistObserve({_map: new Map([[Symbol("PlaylistAPI"), {instance: f.api}]])});
    await f.window.__floggfyExportPlayingPlaylist(5);
    assert.match(f.messages.join("\n"), /line%0Awith%7Cseparators/);
    assert.match(f.messages.join("\n"), /5\|end/);
});
test("native singular album artist, multi-credit normalization and release year match local naming", async () => {
    const item = track("A");
    item.album = {name: "Album", artist: {name: "Various Artists"}};
    item.artists = [{name: "One"}, {name: "Two"}, {name: "One"}];
    item.release = {date: "2024-03-10", precision: "day"};
    const f = fixture([item]); delete f.window.Spicetify;
    f.window.__floggfyPlaylistObserve(f.api);
    await f.window.__floggfyExportPlayingPlaylist(6);
    assert.match(f.messages.join("\n"), /Song%20A\|One%3B%20Two\|Album\|Various%20Artists\|3\|1\|123\|2024/);
    assert.match(f.messages.join("\n"), /6\|end/);
});
test("rejects same-count playlist edits between pages", async () => {
    const items = Array.from({length: 251}, (_, i) => ({...track("A"),
        uri: "spotify:track:" + String(i).padStart(22, "0"), uid: "row-" + i}));
    const f = fixture(items), contents = f.api.getContents.bind(f.api);
    let reads = 0;
    f.api.getContents = async (...args) => {
        if (++reads === 2) items.unshift(items.pop());
        return contents(...args);
    };
    await f.window.__floggfyExportPlayingPlaylist(7);
    assert.match(f.messages.join("\n"), /7\|error\|/);
    assert.doesNotMatch(f.messages.join("\n"), /7\|end/);
});
test("root-library discovery cannot replace the playing-playlist service", async () => {
    const f=fixture();delete f.window.Spicetify;
    f.api._playlistDataClient={};
    f.window.__floggfyPlaylistObserve(f.api);
    f.window.__floggfyPlaylistObserve({
        _rootlistDataClient:{},_playlistDataClient:{},getPlaylist(){},
        async getMetadata(){return {nrWritablePlaylistsAndFolders:5};},
        async getContents(){return {type:"folder",items:[{uri}],totalItemCount:1};}
    });
    await f.window.__floggfyExportPlayingPlaylist(8);
    assert.match(f.messages.join("\n"),/8\|end/);
    assert.doesNotMatch(f.messages.join("\n"),/8\|error/);
});
test("reuses the complete Saved-sort snapshot instead of reading visible rows or refetching", async () => {
    const items=[track("A"),track("B"),track("A")],f=fixture(items);
    let reads=0;
    f.window.__floggfyReadMarkedPlaylistSnapshot=async id=>{
        assert.equal(id,uri);++reads;
        return {uri,name:"Complete native list",items};
    };
    f.api.getContents=()=>assert.fail("complete Saved snapshot should be reused");
    await f.window.__floggfyExportPlayingPlaylist(9);
    assert.equal(reads,1);
    assert.match(f.messages.join("\n"),/9\|begin\|.*\|Complete%20native%20list\|3/);
    assert.match(f.messages.join("\n"),/9\|item\|2\|spotify:track:A{22}/);
});
test("sends only the opaque revision attached to the rows being exported", async () => {
    const f=fixture([track("A")]), read=f.api.getContents.bind(f.api);
    f.api.getMetadata=async()=>({name:"Playlist",snapshotId:"new-metadata"});
    f.api.getContents=async(...args)=>({...await read(...args),snapshotId:"page|revision"});
    await f.window.__floggfyPlaylistDetailsPoll(90);
    const begin=f.messages.find(line=>line.includes("90|begin|"));
    assert.equal(decodeURIComponent(begin.split("|").at(-1)), '["snapshotId","page|revision"]');

    f.window.__floggfyReadMarkedPlaylistSnapshot=async()=>({uri,items:[track("B")]});
    await f.window.__floggfyPlaylistDetailsPoll(91);
    const cached=f.messages.find(line=>line.includes("91|begin|"));
    assert.equal(cached.split("|").at(-1),"1");
    assert.match(f.messages.join("\n"),/91\|item\|0\|spotify:track:B{22}/);
});
test("a complete filtered Saved view cannot truncate the exported playlist",async()=>{
    const f=fixture();
    f.api.getMetadata=async()=>({name:"Unfiltered playlist",totalLength:3,unfilteredTotalLength:3});
    f.window.__floggfyReadMarkedPlaylistSnapshot=async()=>({uri,name:"Filtered view",items:[track("A")]});
    await f.window.__floggfyExportPlayingPlaylist(10);
    assert.match(f.messages.join("\n"),/10\|begin\|.*\|Unfiltered%20playlist\|3/);
    assert.match(f.messages.join("\n"),/10\|item\|2\|/);
});
test("a self-consistent contents page must agree with the metadata track count", async () => {
    for (const metadata of [{totalLength: 2}, {unfilteredTotalLength: 2, totalLength: 1},
        {unfilteredTotalLength: 0, totalLength: 1}]) {
        const f = fixture([track("A")]);
        f.api.getMetadata = async () => metadata;
        await f.window.__floggfyExportPlayingPlaylist(14);
        const messages = f.messages.join("\n");
        assert.match(messages, /14\|error\|/);
        assert.doesNotMatch(messages, /14\|(begin|item|end)\b/);
    }
});
test("an authoritative zero can export an empty playlist", async () => {
    const f = fixture([]);
    f.api.getMetadata = async () => ({unfilteredTotalLength: 0, totalLength: 1});
    await f.window.__floggfyExportPlayingPlaylist(15);
    assert.match(f.messages.join("\n"), /15\|begin\|.*\|0\nFLOGGFY_PLAYLIST_V1:15\|end/);
});
test("native playlist pages may report zero offset while returning the requested rows",async()=>{
    const items=Array.from({length:503},(_,i)=>({...track("A"),uid:"occurrence-"+i})),f=fixture(items);
    const read=f.api.getContents.bind(f.api);
    f.api.getContents=async(...args)=>({...await read(...args),offset:0});
    await f.window.__floggfyExportPlayingPlaylist(11);
    assert.match(f.messages.join("\n"),/11\|item\|502\|/);
    assert.match(f.messages.join("\n"),/11\|end/);
});
test("checks for changes when the service caps page size below the requested limit", async () => {
    const items = [track("A"), track("B"), track("C")];
    const f = fixture(items);
    let reads = 0;
    f.api.getContents = async (id, {offset}) => {
        if (++reads === 2) items.unshift(items.pop());
        return {offset, limit: 2, totalLength: items.length, items: items.slice(offset, offset + 2)};
    };
    await f.window.__floggfyExportPlayingPlaylist(13);
    assert.match(f.messages.join("\n"), /13\|error\|/);
    assert.doesNotMatch(f.messages.join("\n"), /13\|begin\|/);
});
test("details polling reports playing context and reuses complete export validation", async () => {
    const f=fixture();
    f.window.__floggfyPlaylistDetailsPoll(0);
    assert.equal(f.calls.length,0);
    assert.match(f.messages.join("\n"),new RegExp("0\\|context\\|"+uri));
    await f.window.__floggfyPlaylistDetailsPoll(21);
    assert.match(f.messages.join("\n"),/21\|item\|2\|spotify:track:A{22}/);
    assert.match(f.messages.join("\n"),/21\|end/);
    const calls=f.calls.length;
    await f.window.__floggfyPlaylistDetailsPoll(21);
    assert.equal(f.calls.length,calls);
});
test("details polling immediately clears non-playlist and absent contexts", async () => {
    const f=fixture();
    f.state.context.uri="spotify:album:"+"X".repeat(22);
    await f.window.__floggfyPlaylistDetailsPoll(22);
    assert.deepEqual(f.messages,["FLOGGFY_PLAYLIST_V1:0|context|"]);
    assert.equal(f.calls.length,0);
    delete f.state.context;
    await f.window.__floggfyPlaylistDetailsPoll(23);
    assert.equal(f.messages[1],"FLOGGFY_PLAYLIST_V1:0|context|");
});
test("details snapshots reject same-count page edits and context switches", async () => {
    for(const changeContext of [false,true]) {
        const items=Array.from({length:251},(_,i)=>({...track("A"),uid:"row-"+i})),f=fixture(items);
        const read=f.api.getContents.bind(f.api);let reads=0;
        f.api.getContents=async(...args)=>{
            if(++reads===2) {
                if(changeContext)f.state.context.uri="spotify:album:"+"X".repeat(22);
                else items.unshift(items.pop());
            }
            return read(...args);
        };
        await f.window.__floggfyPlaylistDetailsPoll(24);
        assert.match(f.messages.join("\n"),/24\|error\|/);
        assert.doesNotMatch(f.messages.join("\n"),/24\|(?:begin|end)\|?/);
    }
});

test("unchanged details use cheap metadata probes and a revision edit signals one refresh", async () => {
    let now=1000,revision="one",metadataReads=0;
    const f=fixture(Array.from({length:10000},(_,i)=>({...track("A"),uid:"row-"+i})),{now:()=>now});
    f.api.getMetadata=async()=>{++metadataReads;return {name:"Large",unfilteredTotalLength:10000,revision};};
    await f.window.__floggfyPlaylistDetailsPoll(30);
    assert.equal(f.calls.length,80);
    for(let i=0;i<4;++i) {
        now+=60001;await f.window.__floggfyPlaylistDetailsPoll(0);
    }
    assert.equal(metadataReads,5,"only one metadata query per refresh interval");
    assert.equal(f.calls.length,80,"unchanged details must not page through 10,000 entries again");
    assert.equal(f.messages.filter(line=>line.includes("0|changed|")).length,0);
    revision="two";now+=60001;await f.window.__floggfyPlaylistDetailsPoll(0);
    assert.equal(f.messages.filter(line=>line=="FLOGGFY_PLAYLIST_V1:0|changed|"+uri).length,1);
    await f.window.__floggfyPlaylistDetailsPoll(0);
    now+=60001;await f.window.__floggfyPlaylistDetailsPoll(0);
    assert.equal(f.messages.filter(line=>line.includes("0|changed|")).length,1);
    assert.equal(f.calls.length,80);
    await f.window.__floggfyPlaylistDetailsPoll(31);
    assert.equal(f.calls.length,160,"native refresh requests still read the changed playlist");
});
test("late metadata probes cannot invalidate a different playback context", async () => {
    let now=1000,finish;
    const f=fixture(undefined,{now:()=>now});
    f.api.getMetadata=async()=>({name:"First",revision:"one"});
    await f.window.__floggfyPlaylistDetailsPoll(32);
    now+=60001;
    f.api.getMetadata=()=>new Promise(resolve=>{finish=resolve;});
    const pending=f.window.__floggfyPlaylistDetailsPoll(0);
    f.state.context.uri="spotify:playlist:"+"Q".repeat(22);
    f.api.getMetadata=async()=>({name:"Second",revision:"two"});
    await f.window.__floggfyPlaylistDetailsPoll(0);
    finish({name:"First changed",revision:"three"});await pending;
    assert.equal(f.messages.filter(line=>line.includes("0|changed|")).length,0);
    assert.equal(f.calls.length,1);
});

test("details detect count and name changes when metadata has no revision", async () => {
    let now=1000,metadata={name:"First",unfilteredTotalLength:3};
    const f=fixture(undefined,{now:()=>now});
    f.api.getMetadata=async()=>metadata;
    await f.window.__floggfyPlaylistDetailsPoll(33);
    metadata={name:"Renamed",unfilteredTotalLength:3};
    now+=60001;await f.window.__floggfyPlaylistDetailsPoll(0);
    metadata={name:"Renamed",unfilteredTotalLength:4};
    now+=60001;await f.window.__floggfyPlaylistDetailsPoll(0);
    assert.equal(f.messages.filter(line=>line.includes("0|changed|")).length,2);
    assert.equal(f.calls.length,1);
});
test("failed or empty metadata probes preserve the previous snapshot", async () => {
    let now=1000;
    const f=fixture(undefined,{now:()=>now});
    await f.window.__floggfyPlaylistDetailsPoll(34);
    for(const value of [null,undefined,{}]) {
        f.api.getMetadata=async()=>value;
        now+=60001;await f.window.__floggfyPlaylistDetailsPoll(0);
    }
    f.api.getMetadata=async()=>{throw Error("temporary service failure");};
    now+=60001;await f.window.__floggfyPlaylistDetailsPoll(0);
    assert.equal(f.messages.filter(line=>line.includes("0|changed|")).length,0);
    assert.equal(f.calls.length,1);
});

test("starting playback checks edits immediately without paging unchanged contents",async()=>{
    let now=1000,revision="before",metadataReads=0;
    const f=fixture(undefined,{now:()=>now});f.state.isPaused=true;
    f.api.getMetadata=async()=>{++metadataReads;return {name:"Playlist",revision};};
    await f.window.__floggfyPlaylistDetailsPoll(40);
    revision="after";now+=100;f.state.isPaused=false;
    await f.window.__floggfyPlaylistDetailsPoll(0);
    assert.equal(metadataReads,2);
    assert.equal(f.messages.filter(line=>line=="FLOGGFY_PLAYLIST_V1:0|changed|"+uri).length,1);
    f.state.item=track("B");now+=100;
    await f.window.__floggfyPlaylistDetailsPoll(0);
    assert.equal(metadataReads,2,"ordinary track changes must not refetch playlist metadata");
    assert.equal(f.calls.length,1,"metadata checks must not repage unchanged contents");
});

test("restarting a modified playlist discards its old complete Saved snapshot",async()=>{
    const items=Array.from({length:1000},(_,i)=>({...track("A"),uid:"row-"+i}));
    const f=fixture(items),old=items.slice();
    f.api.getMetadata=async()=>({name:"Edited",unfilteredTotalLength:items.length});
    f.window.__floggfyReadMarkedPlaylistSnapshot=async()=>({uri,items:old});
    await f.window.__floggfyPlaylistDetailsPoll(41);
    items.length=800;f.state.context.uri="spotify:playlist:"+"Q".repeat(22);
    await f.window.__floggfyPlaylistDetailsPoll(0);f.state.context.uri=uri;
    await f.window.__floggfyPlaylistDetailsPoll(42);
    assert.match(f.messages.join("\n"),/42\|begin\|[^\n]*\|800(?:\n|$)/);
    assert.match(f.messages.join("\n"),/42\|item\|799\|/);
    assert.doesNotMatch(f.messages.join("\n"),/42\|item\|800\|/);
});
