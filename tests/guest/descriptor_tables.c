// The instructions that read where the system's tables are, which programs may use as well.
#include <stdio.h>
#include <string.h>

int main(void)
{
    struct __attribute__((packed)) { unsigned short limit; unsigned base; unsigned char after[12]; } idt, gdt;
    unsigned short ldt = 0xaaaa, task = 0xaaaa, word = 0xaaaa;
    unsigned ldt32 = 0xaaaaaaaa, task32 = 0xaaaaaaaa, word32 = 0xaaaaaaaa;
    memset(&idt, 0xaa, sizeof(idt));
    memset(&gdt, 0xaa, sizeof(gdt));
    __asm__ volatile("sidt %0" : "=m"(idt));
    __asm__ volatile("sgdt %0" : "=m"(gdt));
    __asm__ volatile("sldt %0" : "=m"(ldt));
    __asm__ volatile("str %0" : "=m"(task));
    __asm__ volatile("smsw %0" : "=m"(word));
    __asm__ volatile("sldt %0" : "=r"(ldt32));
    __asm__ volatile("str %0" : "=r"(task32));
    __asm__ volatile("smsw %0" : "=r"(word32));
    printf("idt %d gdt %d\n", idt.limit != 0xaaaa, gdt.limit != 0xaaaa);
    printf("same in memory and in a register: ldt %d task %d word %d\n", ldt == (ldt32 & 0xffff), task == (task32 & 0xffff),
           word == (word32 & 0xffff));
    printf("protected mode %d\n", word & 1);
    return 0;
}
