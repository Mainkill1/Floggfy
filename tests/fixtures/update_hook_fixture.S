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
download_self:
    .quad 0
download_version:
    .quad 0
download_url:
    .quad 0
download_request:
    .quad 0
ready_self:
    .quad 0
ready_success:
    .byte 0
ready_critical:
    .byte 0
ready_apply:
    .byte 0

    .text
    .p2align 4
    .globl FixtureUpdateDownload
    .seh_proc FixtureUpdateDownload
FixtureUpdateDownload:
    .seh_endprologue
    movq %rcx,download_self(%rip)
    movq %rdx,download_version(%rip)
    movq %r8,download_url(%rip)
    movq %r9,download_request(%rip)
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
    movq %rcx,ready_self(%rip)
    movb %dl,ready_success(%rip)
    movb %r8b,ready_critical(%rip)
    movb %r9b,ready_apply(%rip)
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

    .p2align 4
    .globl FixtureArgumentsOk
    .seh_proc FixtureArgumentsOk
FixtureArgumentsOk:
    .seh_endprologue
    xorl %eax,%eax
    cmpq $1,download_self(%rip)
    jne 1f
    cmpq $2,download_version(%rip)
    jne 1f
    cmpq $3,download_url(%rip)
    jne 1f
    cmpq $4,download_request(%rip)
    jne 1f
    cmpq $5,ready_self(%rip)
    jne 1f
    cmpb $1,ready_success(%rip)
    jne 1f
    cmpb $0,ready_critical(%rip)
    jne 1f
    cmpb $1,ready_apply(%rip)
    jne 1f
    movl $1,%eax
1:
    ret
    .seh_endproc
