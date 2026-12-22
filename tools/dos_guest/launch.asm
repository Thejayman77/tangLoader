; Direct EXEC of the program named in a TL93 request.
cpu 8086
bits 16
org 100h
    cli
    mov sp,stack_top
    sti
    mov bx,(stack_top-$$+100h+15)/16
    mov ah,4ah
    int 21h
    jc fail
    mov dx,request
    mov ax,3d00h
    int 21h
    jc fail
    mov bx,ax
    mov dx,buf
    mov cx,199
    mov ah,3fh
    int 21h
    jc fail
    push ax
    mov ah,3eh
    int 21h
    pop ax
    jc fail
    cld
    mov si,buf
    jmp current
fail:
    mov dx,error
    mov ah,9
    int 21h
    mov ax,4c01h
    int 21h
current:
    cmp ax,198
    jne fail
    mov di,magic
    mov cx,4
    repe cmpsb
    jne fail
    ; Fixed fields of 64,64,66 bytes. Preserve a terminated PSP tail.
    cmp byte [dir+63],0
    jne fail
    cmp byte [program+63],0
    jne fail
    mov bx,tail
    xor ax,ax
    mov al,[bx]
    cmp al,64
    ja fail
    mov di,ax
    cmp byte [bx+di+1],13
    jne fail
    mov si,dir
    mov di,program
run:
    mov [params+2],bx
    mov dx,request
    mov ah,41h
    int 21h
    jc fail
    mov ah,0dh
    int 21h
    mov dx,si
    mov ah,3bh
    int 21h
    jc fail
    mov dx,di
    mov bx,params
    mov [bx+4],ds
    mov [bx+8],ds
    mov [bx+12],ds
    mov [saved],sp
    mov ax,4b00h
    int 21h
    cli
    mov ax,cs
    mov ss,ax
    mov sp,[cs:saved]
    mov ds,ax
    mov es,ax
    sti
    jnc done
    jmp fail
done:
    mov ah,0dh
    int 21h
    mov ax,0d091h
    out 0e0h,ax
wait_menu:
    sti
    hlt
    jmp wait_menu
request db 'C:\TL91.REQ',0
error db 'DOS shortcut failed. Check game files.',13,10,'$'
params dw 0,tail,0,5ch,0,6ch,0
saved dw 0
magic db 'TL93'
buf times 4 db 0
dir times 64 db 0
program times 64 db 0
tail times 67 db 0
align 16
times 512 db 0
stack_top:
