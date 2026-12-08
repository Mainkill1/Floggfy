(() => {
    "use strict";
    if (window.__floggfyExportPlayingPlaylist) return;
    const own = (object, key) => object && typeof object === "object" ?
        Object.getOwnPropertyDescriptor(object, key)?.value : undefined;
    const method = (object, key) => typeof object?.[key] === "function" ? object[key] : undefined;
    const playlistUri = /^spotify:playlist:[A-Za-z0-9]{22}$/;
    const mediaUri = /^spotify:(?:track|episode):[A-Za-z0-9]{22}$/;
    let service, serviceRank=0, lastRequest = 0;
    let metadataView = {uri:"", signature:"", next:0}, probeSequence=0, wasPlaying=false;
    const compatible = api => method(api, "getContents") && method(api, "getMetadata");
    const rememberService=(api,rank)=>{
        if(compatible(api)&&rank>serviceRank){service=api;serviceRank=rank;}
    };
    window.__floggfyPlaylistObserve = object => {
        const candidate = own(object, "playlistAPI");
        rememberService(candidate,3);
        try {
            let count = 0;
            for (const [key, value] of Map.prototype.entries.call(own(object, "_map"))) {
                if (++count > 160) break;
                if (String(key) === "Symbol(PlaylistAPI)") {
                    const api = own(value, "instance");
                    rememberService(api,4);
                }
            }
        } catch (_) {}
        // Native React providers also retain the service directly.
        // RootlistAPI also has getPlaylist/getMetadata, but its zero-argument
        // getContents returns folders. It must never replace PlaylistAPI.
        if (compatible(object) && object.getContents.length >= 1 && !own(object,"_rootlistDataClient"))
            rememberService(object,method(object,"_getPlaylistDecorationPolicies")||own(object,"_playlistDataClient")?2:1);
    };
    const text = value => typeof value === "string" ? value.slice(0, 2048).replace(/[\uD800-\uDBFF]$/, "") : "";
    const name = object => text(own(object, "name"));
    const integer = value => Number.isSafeInteger(value) && value >= 0 && value <= 1e7 ? value : 0;
    const artists = object => {
        const values = own(object, "artists") || own(object, "artist");
        const items = Array.isArray(values) ? values : Array.isArray(own(values, "items")) ? values.items : values ? [values] : [];
        return text([...new Set(items.slice(0, 32).map(item => text(item) || name(item) || name(own(item, "profile"))).filter(Boolean))].join("; "));
    };
    const year = (item, album) => {
        const metadata = own(item, "metadata");
        for (const release of [own(metadata, "release_date"), own(metadata, "year"),
            own(item, "release"), own(item, "releaseDate"), own(album, "releaseDate"), own(album, "date")]) {
            const value = typeof release === "string" || typeof release === "number" ? String(release) :
                own(release, "isoString") || own(release,"date") || String(own(release, "year") || "");
            if (/^[1-9]\d{3}(?:-|$)/.test(value)) return Number(value.slice(0, 4));
        }
        return 0;
    };
    const itemOf = row => own(row, "track") || own(row, "item") || row;
    const identity = row => text(own(row, "uid") || own(itemOf(row), "uid")) + "|" +
        (own(itemOf(row), "uri") || own(row, "uri"));
    const validCount = count => Number.isSafeInteger(count) && count >= 0;
    const pageOffsetMatches=(page,offset)=>own(page,"offset")===undefined||own(page,"offset")===0||own(page,"offset")===offset;
    const expectedPageSize=(page,offset,total)=>{
        const limit=own(page,"limit");
        return Math.min(Number.isSafeInteger(limit)&&limit>0&&limit<=250?limit:250,total-offset);
    };
    const rowRevision = response => {
        for(const key of ["snapshotId","snapshot_id","revision"]) {
            const value=own(response,key);
            if((typeof value==="string"&&value.length&&value.length<=512)||Number.isSafeInteger(value))
                return JSON.stringify([key,value]);
        }
        return "";
    };
    // A metadata revision detects same-length edits without paging the playlist.
    // Count/name still catch additions/removals/renames on older API versions.
    const metadataSignature = metadata => {
        const nested=own(metadata,"metadata"), fields=[];
        for(const key of ["revision","snapshotId","snapshot_id"]) {
            const value=own(metadata,key)??own(nested,key);
            fields.push(typeof value==="string"?text(value):Number.isSafeInteger(value)?String(value):"");
        }
        const unfilteredLength=own(metadata,"unfilteredTotalLength");
        const length=validCount(unfilteredLength)?unfilteredLength:own(metadata,"totalLength");
        const label=name(metadata)||name(nested);
        if(!fields.some(Boolean)&&!validCount(length)&&!label)return "";
        fields.push(validCount(length)?length:null,label);
        return JSON.stringify(fields);
    };
    const rememberMetadata = (uri,metadata) => {
        metadataView={uri,signature:metadataSignature(metadata),next:Date.now()+60000};
        ++probeSequence; // Ignore an older metadata query still in flight.
    };
    const probeMetadata = async uri => {
        const api=window.Spicetify?.Platform?.PlaylistAPI||service;
        if(!compatible(api)||Date.now()<metadataView.next)return;
        metadataView.next=Date.now()+60000;
        const sequence=++probeSequence;
        try {
            const metadata=await api.getMetadata(uri);
            if(sequence!==probeSequence||metadataView.uri!==uri||
                own(own(window.__floggfyMarkedCurrentPlayer?.()?.getState?.(),"context"),"uri")!==uri)return;
            const signature=metadataSignature(metadata),previous=metadataView.signature;
            if(!signature)return;
            metadataView.signature=signature;
            if(previous&&signature!==previous)console.log("FLOGGFY_PLAYLIST_V1:0|changed|"+uri);
        }catch(_) {} // A failed probe preserves the last usable snapshot.
    };
    // Context reports are cheap and continue while a user export owns the native
    // worker. Only native-assigned positive requests fetch the complete list.
    window.__floggfyPlaylistDetailsPoll = request => {
        let uri,state;
        try {state=window.__floggfyMarkedCurrentPlayer?.()?.getState?.();uri=own(own(state,"context"),"uri");} catch (_) {}
        const playing=playlistUri.test(uri)?uri:"";
        const active=!!playing&&(own(state,"isPaused")===false||own(state,"isPlaying")===true);
        if(active&&!wasPlaying)metadataView.next=0;
        wasPlaying=active;
        console.log("FLOGGFY_PLAYLIST_V1:0|context|"+playing);
        if(metadataView.uri!==playing) {
            metadataView={uri:playing,signature:"",next:0};++probeSequence;
        }
        if(playing&&Number.isSafeInteger(request)&&request>0)
            return window.__floggfyExportPlayingPlaylist(request);
        if(playing)return probeMetadata(playing);
    };
    window.__floggfyExportPlayingPlaylist = async request => {
        if (!Number.isSafeInteger(request) || request <= 0 || request === lastRequest) return;
        lastRequest = request;
        const emit = fields => console.log("FLOGGFY_PLAYLIST_V1:" + fields.join("|"));
        let timer;
        try {
            const run = async () => {
                const player = window.__floggfyMarkedCurrentPlayer?.();
                const state = player?.getState?.();
                const uri = own(own(state, "context"), "uri");
                if (!playlistUri.test(uri)) throw Error("Start playback from a playlist before exporting.");
                const api = window.Spicetify?.Platform?.PlaylistAPI || service;
                let snapshot;
                try {snapshot=await window.__floggfyReadMarkedPlaylistSnapshot?.(uri);}catch(_) {}
                if(snapshot?.uri!==uri||!Array.isArray(snapshot?.items))snapshot=null;
                if (!snapshot&&!compatible(api)) throw Error("The playing playlist service is unavailable in this Spotify version.");
                const metadata = compatible(api)?await api.getMetadata(uri):snapshot;
                const unfilteredLength = own(metadata, "unfilteredTotalLength");
                const fullLength = validCount(unfilteredLength) ? unfilteredLength : own(metadata, "totalLength");
                // cacheAll may describe a filtered view; Saved's completeness
                // proof must also agree with the playlist's unfiltered size.
                if (snapshot && validCount(fullLength) && snapshot.items.length !== fullLength) snapshot = null;
                if(!snapshot&&!compatible(api))throw Error("The complete playlist service is unavailable.");
                const rows = [], identities = [],occurrences=new Set();
                let total;
                let pagesRead = 0;
                let revision;
                // Metadata and cached rows can describe different versions.
                // Only carry an opaque token supplied alongside all the rows.
                const observeRevision = response => {
                    const current = rowRevision(response);
                    revision = revision === undefined || revision === current ? current : "";
                };
                const consume=items=>{
                    for (const row of items) {
                        const item = itemOf(row);
                        const id = own(item, "uri") || own(row, "uri");
                        const uid=text(own(row,"uid")||own(item,"uid"));
                        if(uid&&occurrences.has(uid))throw Error("Could not read the complete playlist: a page repeated an occurrence. Try again.");
                        if(uid)occurrences.add(uid);
                        if (!mediaUri.test(id) || !name(item))
                            throw Error("The playlist contains an unavailable or unsupported item.");
                        const album = own(item, "album") || own(item, "show");
                        rows.push([id, name(item), artists(item), name(album), artists(album),
                            integer(own(item, "trackNumber")), integer(own(item, "discNumber")),
                            integer(Math.round((own(own(item, "duration"), "milliseconds") ||
                                own(item, "durationMs") || 0) / 1000)), year(item, album),
                            own(item,"isPlayable")===false||own(item,"isAvailable")===false?0:1]);
                        identities.push(identity(row));
                    }
                };
                if(snapshot) {
                    total=snapshot.items.length;
                    if(total>10000)throw Error("The playlist exceeds the 10,000-entry export limit.");
                    observeRevision(snapshot);
                    consume(snapshot.items);
                }else do {
                    const offset = rows.length;
                    const page = await api.getContents(uri, {offset, limit: 250});
                    ++pagesRead;
                    const length = own(page, "totalLength"), items = own(page, "items");
                    if (!validCount(length) || length > 10000 || (validCount(fullLength) && length !== fullLength) ||
                        (total !== undefined && total !== length) || !Array.isArray(items) || items.length !== expectedPageSize(page,offset,length) ||
                        !pageOffsetMatches(page,offset) ||
                        offset + items.length > length || (!items.length && offset < length))
                        throw Error("Could not read the complete playlist. Try exporting again.");
                    total = length;observeRevision(page);consume(items);
                } while (rows.length < total);
                // Pagination without a stable revision can mix two versions
                // of a playlist. Verify occurrence order before publishing.
                if (pagesRead > 1) for (let offset = 0; offset < total;) {
                    const page = await api.getContents(uri, {offset, limit: 250});
                    const items = own(page, "items");
                    if (own(page, "totalLength") !== total || !Array.isArray(items) || !items.length || items.length !== expectedPageSize(page,offset,total) ||
                        !pageOffsetMatches(page,offset) ||
                        offset + items.length > total || items.some((row, index) => identity(row) !== identities[offset + index]))
                        throw Error("The playlist changed while its contents were being read. Try again.");
                    observeRevision(page);
                    offset += items.length;
                }
                if (own(own(player.getState(), "context"), "uri") !== uri)
                    throw Error("The playing playlist changed during export. Try again.");
                if (lastRequest !== request) return;
                rememberMetadata(uri,metadata);
                const label = name(snapshot) || name(metadata) || text(own(own(metadata, "metadata"), "name")) ||
                    text(own(own(state,"context")?.metadata,"context_description")) || "Playlist";
                const header=[request, "begin", uri, encodeURIComponent(label), total];
                if(revision)header.push(encodeURIComponent(revision));
                emit(header);
                let batch = "";
                rows.forEach((row, index) => {
                    const line = [request, "item", index, row[0],
                        ...row.slice(1).map(value => encodeURIComponent(String(value)))].join("|");
                    if (batch && batch.length + line.length + 1 > 32000) {
                        console.log("FLOGGFY_PLAYLIST_V1:" + batch); batch = "";
                    }
                    batch += (batch ? "\n" : "") + line;
                });
                if (batch) console.log("FLOGGFY_PLAYLIST_V1:" + batch);
                emit([request, "end"]);
            };
            await Promise.race([run(), new Promise((_, reject) => {
                timer = setTimeout(() => { if (lastRequest === request) lastRequest = -request;
                    reject(Error("Reading the playlist timed out. Try exporting again.")); }, 30000);
            })]);
        } catch (error) {
            emit([request, "error", encodeURIComponent(text(error?.message) || "Playlist export failed.")]);
        } finally { clearTimeout(timer); }
    };
})();
