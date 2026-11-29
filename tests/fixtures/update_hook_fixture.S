    .section .rdata,"dr"
download_log:
    .asciz "Starting download of update version %s from url %s"
ready_log:
    .asciz "Client update ready: success=%s, critical=%s, apply_update=%s, force_auto_update=%s"
update_url:
    .asciz "https://spclient.wg.spotify.com/desktop-update/v2/update"

    .data
    .align 8
download_calls:
    .quad 0
ready_calls:
    .quad 0

    .text
    .p2align 4
    .globl FixtureUpdateDownload
    .seh_proc FixtureUpdateDownload
FixtureUpdateDownload:
    .seh_endprologue
    leaq download_log(%rip),%r9
    lock incq download_calls(%rip)
    ret
    .fill 0xa50-(.-FixtureUpdateDownload),1,0x90
    .seh_endproc

    .p2align 4
    .globl FixtureUpdateReady
    .seh_proc FixtureUpdateReady
FixtureUpdateReady:
    .seh_endprologue
    leaq ready_log(%rip),%r9
    lock incq ready_calls(%rip)
    ret
    .fill 0x220-(.-FixtureUpdateReady),1,0x90
    .seh_endproc

    .p2align 4
    .globl FixtureDownloadCalls
    .seh_proc FixtureDownloadCalls
FixtureDownloadCalls:
    .seh_endprologue
    movq download_calls(%rip),%rax
    ret
    .seh_endproc

    .p2align 4
    .globl FixtureReadyCalls
    .seh_proc FixtureReadyCalls
FixtureReadyCalls:
    .seh_endprologue
    movq ready_calls(%rip),%rax
    ret
    .seh_endproc
