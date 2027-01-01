/*
 * owsh.c - OWsh (OpenWindows Shell) userspace command shell (.owx)
 *
 * OWsh is PowerShell-inspired but OWsh-native: object-oriented command model,
 * Verb-Noun commands, no .NET / CLR. This is the userspace shell frontend;
 * the kernel debug shell (kernel/shell/shell.c) carries the richer Ring-0
 * object pipeline/runtime.
 *
 * C99 freestanding. Zero dynamic heap allocation.
 */

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "../owx_gate.h"

#define OWSH_MAX_LINE 256
#define OWSH_MAX_ARGS 16

static bool owsh_eqi(const char *a,const char *b){
    size_t i=0; if(!a||!b) return false;
    while(a[i]&&b[i]){ char ca=a[i], cb=b[i]; if(ca>='A'&&ca<='Z') ca=(char)(ca+32); if(cb>='A'&&cb<='Z') cb=(char)(cb+32); if(ca!=cb) return false; i++; }
    return a[i]=='\0'&&b[i]=='\0';
}
static void owsh_copy(char *dst, size_t cap, const char *src){ size_t i=0; if(!dst||cap==0) return; if(!src){dst[0]=0; return;} while(src[i] && i+1<cap){dst[i]=src[i]; i++;} dst[i]=0; }

static const char *owsh_resolve(const char *cmd){
    if(!cmd||!*cmd) return "";
    if(owsh_eqi(cmd,"Get-Help")||owsh_eqi(cmd,"help")||owsh_eqi(cmd,"?")) return "Get-Help";
    if(owsh_eqi(cmd,"Get-Command")||owsh_eqi(cmd,"gcm")) return "Get-Command";
    if(owsh_eqi(cmd,"Get-Location")||owsh_eqi(cmd,"gl")||owsh_eqi(cmd,"pwd")) return "Get-Location";
    if(owsh_eqi(cmd,"Get-Process")||owsh_eqi(cmd,"gps")||owsh_eqi(cmd,"ps")) return "Get-Process";
    if(owsh_eqi(cmd,"Get-OWVersion")||owsh_eqi(cmd,"version")) return "Get-OWVersion";
    if(owsh_eqi(cmd,"Get-OWIdentity")||owsh_eqi(cmd,"whoami")) return "Get-OWIdentity";
    if(owsh_eqi(cmd,"Write-Output")||owsh_eqi(cmd,"echo")||owsh_eqi(cmd,"write")) return "Write-Output";
    if(owsh_eqi(cmd,"Clear-Host")||owsh_eqi(cmd,"cls")||owsh_eqi(cmd,"clear")) return "Clear-Host";
    if(owsh_eqi(cmd,"Exit")||owsh_eqi(cmd,"exit")||owsh_eqi(cmd,"quit")) return "Exit";
    if(owsh_eqi(cmd,"Start-OWDesktop")||owsh_eqi(cmd,"startwm")||owsh_eqi(cmd,"wm")||owsh_eqi(cmd,"win")) return "Start-OWDesktop";
    if(owsh_eqi(cmd,"Get-ChildItem")||owsh_eqi(cmd,"ls")||owsh_eqi(cmd,"dir")) return "Get-ChildItem";
    return cmd;
}

static void owsh_prompt(void){
    owx_puts("PS OW:/> ");
}

static void owsh_print_obj_header(const char *type){ owx_puts("["); owx_puts(type); owx_puts("]\r\n"); }
static void owsh_print_kv(const char *k, const char *v){ owx_puts("  "); owx_puts(k); owx_puts(": "); owx_puts(v); owx_puts("\r\n"); }

static int owsh_split(char *line, char *argv[], int max_args){
    int argc=0; size_t i=0; bool in=false;
    while(line[i] && argc < max_args){
        if(line[i]==' '||line[i]=='\t'||line[i]=='\r'||line[i]=='\n'){ line[i]='\0'; in=false; i++; continue; }
        if(!in){ argv[argc++]=&line[i]; in=true; }
        i++;
    }
    if(in) { /* already counted */ }
    /* null terminate last token already by loop */
    (void)in;
    return argc;
}

static int owsh_execute(int argc, char *argv[]){
    const char *cmd;
    if(argc<=0) return 0;
    cmd = owsh_resolve(argv[0]);

    if(owsh_eqi(cmd,"Get-Help")){
        owsh_print_obj_header("OW.HelpInfo");
        owsh_print_kv("Shell","OWsh (OpenWindows Shell)");
        owsh_print_kv("Model","Object-oriented, Verb-Noun, no .NET");
        owsh_print_kv("Commands","Get-Help Get-Command Get-Location Get-ChildItem Get-Process Get-OWVersion Get-OWIdentity Write-Output Clear-Host Start-OWDesktop Exit");
        owsh_print_kv("Note","Kernel debug shell provides full object pipeline/runtime.");
        return 0;
    }
    if(owsh_eqi(cmd,"Get-Command")){
        const char *names[] = {"Get-Help","Get-Command","Get-Location","Get-ChildItem","Get-Process","Get-OWVersion","Get-OWIdentity","Write-Output","Clear-Host","Start-OWDesktop","Exit",0};
        int i=0; owsh_print_obj_header("OW.CommandInfo[]");
        while(names[i]){ owx_puts("  "); owx_puts(names[i]); owx_puts("\r\n"); i++; }
        return 0;
    }
    if(owsh_eqi(cmd,"Get-Location")){
        owsh_print_obj_header("OW.PathInfo");
        owsh_print_kv("Path","/"); /* userspace VFS cwd wiring pending */
        return 0;
    }
    if(owsh_eqi(cmd,"Get-ChildItem")){
        owsh_print_obj_header("OW.Item[]");
        owsh_print_kv("Status","Directory listing requires VFS syscall wiring in this userspace shell.");
        return 0;
    }
    if(owsh_eqi(cmd,"Get-Process")){
        owsh_print_obj_header("OW.Process");
        owsh_print_kv("Name","owsh");
        owx_puts("  Id: "); owx_put_i64(owx_getpid()); owx_puts("\r\n");
        return 0;
    }
    if(owsh_eqi(cmd,"Get-OWVersion")){
        owsh_print_obj_header("OW.Version");
        owsh_print_kv("Product","OpenWindows");
        owsh_print_kv("Shell","OWsh");
        owsh_print_kv("Mode","Userspace (.owx)");
        return 0;
    }
    if(owsh_eqi(cmd,"Get-OWIdentity")){
        owsh_print_obj_header("OW.Identity");
        owx_puts("  Pid: "); owx_put_i64(owx_getpid()); owx_puts("\r\n");
        return 0;
    }
    if(owsh_eqi(cmd,"Write-Output")){
        int i; for(i=1;i<argc;i++){ if(i>1) owx_putc(' '); owx_puts(argv[i]); } owx_puts("\r\n"); return 0;
    }
    if(owsh_eqi(cmd,"Clear-Host")){
        owx_puts("\x1b[2J\x1b[H"); return 0;
    }
    if(owsh_eqi(cmd,"Start-OWDesktop")){
        owx_puts("[OWSH] Start-OWDesktop: launch startwm/owwm via process service (adapter wiring).\r\n");
        return 0;
    }
    if(owsh_eqi(cmd,"Exit")){
        return 1;
    }

    owx_puts("[OWSH] Unknown command: ");
    owx_puts(argv[0]);
    owx_puts(". Use Get-Command.\r\n");
    return 0;
}

/*
 * owsh_main - userspace entry point.
 * If args are provided, execute them as a single command; otherwise show banner.
 * Interactive REPL is available when console input is present.
 */
int owsh_main(int argc, const char *const *argv)
{
    char line[OWSH_MAX_LINE];
    size_t len = 0;
    bool interactive = true;

    owx_puts("OWsh - OpenWindows Shell (userspace, no .NET)\r\n");
    owx_puts("Type 'Get-Help' for commands. Everything is an object.\r\n");

    if (argc > 1 && argv && argv[1]) {
        /* execute first arg as command line */
        char buf[OWSH_MAX_LINE]; char *av[OWSH_MAX_ARGS]; int ac;
        owsh_copy(buf, sizeof(buf), argv[1]);
        ac = owsh_split(buf, av, OWSH_MAX_ARGS);
        if (ac > 0) (void)owsh_execute(ac, av);
        return 0;
    }

    owsh_prompt();
    for (;;) {
        int c = owx_getc();
        if (c < 0) {
            /* no input available; if not interactive, exit */
            if (!interactive) break;
            owx_sleep(1);
            continue;
        }
        interactive = true;
        if (c == '\r' || c == '\n') {
            char buf[OWSH_MAX_LINE]; char *av[OWSH_MAX_ARGS]; int ac; int r;
            owx_puts("\r\n");
            line[len] = '\0';
            owsh_copy(buf, sizeof(buf), line);
            ac = owsh_split(buf, av, OWSH_MAX_ARGS);
            if (ac > 0) {
                r = owsh_execute(ac, av);
                if (r == 1) { owx_puts("[OWSH] Exit\r\n"); return 0; }
            }
            len = 0;
            owsh_prompt();
            continue;
        }
        if ((c == 8 || c == 127) && len > 0) { len--; owx_puts("\b \b"); continue; }
        if (c >= 32 && c < 127 && len + 1 < sizeof(line)) {
            line[len++] = (char)c;
            owx_putc((char)c);
        }
        if (len + 1 >= sizeof(line)) {
            owx_puts("\r\n[OWSH] line too long\r\n");
            len = 0;
            owsh_prompt();
        }
    }

    return 0;
}
