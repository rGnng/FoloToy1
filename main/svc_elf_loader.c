#include "svc_elf_loader.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include <ctype.h>
#include "esp_log.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "soc/soc.h"
#include "esp32c3/rom/tjpgd.h"
#include "miniz.h"

static const char *TAG = "elf_loader";

// ---- Minimal ELF32 definitions (RISC-V) ----
#define EI_NIDENT       16
#define ELFMAG0         0x7f
#define ELFMAG1         'E'
#define ELFMAG2         'L'
#define ELFMAG3         'F'
#define ELFCLASS32      1
#define ELFDATA2LSB     1
#define ET_DYN          3
#define EM_RISCV        243

#define PT_LOAD         1
#define PT_DYNAMIC      2

#define DT_NULL         0
#define DT_PLTRELSZ     2
#define DT_HASH         4
#define DT_STRTAB       5
#define DT_SYMTAB       6
#define DT_RELA         7
#define DT_RELASZ       8
#define DT_RELAENT      9
#define DT_SYMENT       11
#define DT_JMPREL       23
#define DT_INIT_ARRAY   25
#define DT_FINI_ARRAY   26
#define DT_INIT_ARRAYSZ 27
#define DT_FINI_ARRAYSZ 28

#define SHN_UNDEF       0

#define R_RISCV_NONE      0
#define R_RISCV_32        1
#define R_RISCV_RELATIVE  3
#define R_RISCV_JUMP_SLOT 5

#define ELF32_R_SYM(i)   ((i) >> 8)
#define ELF32_R_TYPE(i)  ((uint8_t)(i))

typedef struct {
    uint8_t  e_ident[EI_NIDENT];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
} Elf32_Ehdr;

typedef struct {
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
} Elf32_Phdr;

typedef struct {
    int32_t  d_tag;
    uint32_t d_val;
} Elf32_Dyn;

typedef struct {
    uint32_t st_name;
    uint32_t st_value;
    uint32_t st_size;
    uint8_t  st_info;
    uint8_t  st_other;
    uint16_t st_shndx;
} Elf32_Sym;

typedef struct {
    uint32_t r_offset;
    uint32_t r_info;
    int32_t  r_addend;
} Elf32_Rela;

typedef struct {
    uint32_t sh_name;
    uint32_t sh_type;
    uint32_t sh_flags;
    uint32_t sh_addr;
    uint32_t sh_offset;
    uint32_t sh_size;
    uint32_t sh_link;
    uint32_t sh_info;
    uint32_t sh_addralign;
    uint32_t sh_entsize;
} Elf32_Shdr;

// ---- Exported Host C-runtime / libgcc symbol table ----
typedef struct {
    const char *name;
    const void *addr;
} host_sym_t;

// Libgcc soft-float & 64-bit integer helpers (RISC-V rv32imc)
extern int64_t  __divdi3(int64_t, int64_t);
extern uint64_t __udivdi3(uint64_t, uint64_t);
extern int64_t  __moddi3(int64_t, int64_t);
extern uint64_t __umoddi3(uint64_t, uint64_t);
extern float    __addsf3(float, float);
extern float    __subsf3(float, float);
extern float    __mulsf3(float, float);
extern float    __divsf3(float, float);
extern float    __floatsisf(int32_t);
extern float    __floatunsisf(uint32_t);
extern int32_t  __fixsfsi(float);
extern uint32_t __fixunssfsi(float);
extern int      __eqsf2(float, float);
extern int      __nesf2(float, float);
extern int      __ltsf2(float, float);
extern int      __lesf2(float, float);
extern int      __gtsf2(float, float);
extern int      __gesf2(float, float);
extern double   __extendsfdf2(float);
extern float    __truncdfsf2(double);
extern double   __adddf3(double, double);
extern double   __subdf3(double, double);
extern double   __muldf3(double, double);
extern double   __divdf3(double, double);
extern double   __floatsidf(int32_t);
extern double   __floatunsidf(uint32_t);
extern int32_t  __fixdfsi(double);
extern uint32_t __fixunsdfsi(double);
extern int      __ltdf2(double, double);
extern int      __ledf2(double, double);
extern int      __gtdf2(double, double);
extern int      __gedf2(double, double);
extern int      __eqdf2(double, double);
extern int      __nedf2(double, double);

#define SYM(fn) { #fn, (const void *)(uintptr_t)(fn) }

static const host_sym_t s_host_syms[] = {
    // Memory
    SYM(memcpy), SYM(memset), SYM(memmove), SYM(memcmp),
    SYM(malloc), SYM(calloc), SYM(realloc), SYM(free),
    // Strings
    SYM(strlen), SYM(strnlen), SYM(strcmp), SYM(strncmp),
    SYM(strcpy), SYM(strncpy), SYM(strchr), SYM(strrchr),
    SYM(strstr), SYM(atoi), SYM(strtol),
    // Formatting / IO
    SYM(snprintf), SYM(vsnprintf), SYM(sprintf), SYM(printf), SYM(puts),
    // ESP32-C3 Silicon ROM codecs (0 bytes Flash: JPEG + zlib/PNG inflate)
    SYM(jd_prepare), SYM(jd_decomp), SYM(tinfl_decompress),
    // Math
    SYM(sinf), SYM(cosf), SYM(sqrtf), SYM(fabsf), SYM(floorf), SYM(ceilf),
    // 64-bit integer helpers
    SYM(__divdi3), SYM(__udivdi3), SYM(__moddi3), SYM(__umoddi3),
    // Soft-float helpers
    SYM(__addsf3), SYM(__subsf3), SYM(__mulsf3), SYM(__divsf3),
    SYM(__floatsisf), SYM(__floatunsisf), SYM(__fixsfsi), SYM(__fixunssfsi),
    SYM(__eqsf2), SYM(__nesf2), SYM(__ltsf2), SYM(__lesf2), SYM(__gtsf2), SYM(__gesf2),
    SYM(__extendsfdf2), SYM(__truncdfsf2),
    SYM(__adddf3), SYM(__subdf3), SYM(__muldf3), SYM(__divdf3),
    SYM(__floatsidf), SYM(__floatunsidf), SYM(__fixdfsi), SYM(__fixunsdfsi),
    SYM(__ltdf2), SYM(__ledf2), SYM(__gtdf2), SYM(__gedf2), SYM(__eqdf2), SYM(__nedf2),
    { NULL, NULL }
};

static uintptr_t resolve_host_symbol(const char *name)
{
    if (!name) return 0;
    for (int i = 0; s_host_syms[i].name != NULL; i++) {
        if (strcmp(s_host_syms[i].name, name) == 0) {
            return (uintptr_t)s_host_syms[i].addr;
        }
    }
    return 0;
}

static bool vaddr_in_span(uint32_t vaddr, uint32_t size, uint32_t min_vaddr, uint32_t span)
{
    if (vaddr < min_vaddr) return false;
    uint32_t off = vaddr - min_vaddr;
    if (off > span || size > span - off) return false;
    return true;
}

static esp_err_t apply_rela_table(uint8_t *seg_dram, uint32_t min_vaddr, uint32_t span,
                                  uintptr_t load_bias,
                                  const Elf32_Sym *symtab, const char *strtab,
                                  uint32_t rela_vaddr, uint32_t rela_sz, uint32_t rela_ent)
{
    if (rela_vaddr == 0 || rela_sz == 0) return ESP_OK;
    if (rela_ent == 0) rela_ent = sizeof(Elf32_Rela);
    if (rela_ent < sizeof(Elf32_Rela)) return ESP_ERR_INVALID_SIZE;
    if (!vaddr_in_span(rela_vaddr, rela_sz, min_vaddr, span)) return ESP_ERR_INVALID_ARG;

    uint32_t count = rela_sz / rela_ent;
    const uint8_t *base = seg_dram + (rela_vaddr - min_vaddr);

    for (uint32_t i = 0; i < count; i++) {
        const Elf32_Rela *r = (const Elf32_Rela *)(base + i * rela_ent);
        uint32_t type = ELF32_R_TYPE(r->r_info);
        uint32_t sym_idx = ELF32_R_SYM(r->r_info);

        if (type == R_RISCV_NONE) continue;
        if (!vaddr_in_span(r->r_offset, sizeof(uint32_t), min_vaddr, span)) {
            ESP_LOGE(TAG, "Reloc offset out of bounds: 0x%08x", (unsigned)r->r_offset);
            return ESP_ERR_INVALID_ARG;
        }
        uint32_t *where = (uint32_t *)(seg_dram + (r->r_offset - min_vaddr));

        if (type == R_RISCV_RELATIVE) {
            *where = (uint32_t)(load_bias + (intptr_t)r->r_addend);
        } else if (type == R_RISCV_32 || type == R_RISCV_JUMP_SLOT) {
            if (!symtab || !strtab) return ESP_ERR_INVALID_STATE;
            const Elf32_Sym *sym = &symtab[sym_idx];
            uintptr_t sym_addr = 0;
            if (sym->st_shndx != SHN_UNDEF) {
                sym_addr = load_bias + sym->st_value;
            } else {
                const char *name = strtab + sym->st_name;
                sym_addr = resolve_host_symbol(name);
                if (sym_addr == 0) {
                    ESP_LOGE(TAG, "Unresolved external symbol: '%s'", name);
                    return ESP_ERR_NOT_FOUND;
                }
            }
            *where = (type == R_RISCV_32)
                ? (uint32_t)(sym_addr + (intptr_t)r->r_addend)
                : (uint32_t)sym_addr;
        } else {
            ESP_LOGE(TAG, "Unsupported RISC-V relocation type %u at 0x%08x",
                     (unsigned)type, (unsigned)r->r_offset);
            return ESP_ERR_NOT_SUPPORTED;
        }
    }
    return ESP_OK;
}

bool svc_elf_read_meta(const char *path, folo_app_meta_t *out_meta)
{
    if (out_meta) memset(out_meta, 0, sizeof(*out_meta));
    if (!path || !out_meta) return false;

    FILE *fp = fopen(path, "rb");
    if (!fp) return false;

    Elf32_Ehdr ehdr;
    bool found = false;
    char *shstr = NULL;

    if (fread(&ehdr, 1, sizeof(ehdr), fp) != sizeof(ehdr)) goto cleanup;
    if (ehdr.e_ident[0] != ELFMAG0 || ehdr.e_ident[1] != ELFMAG1 ||
        ehdr.e_ident[2] != ELFMAG2 || ehdr.e_ident[3] != ELFMAG3 ||
        ehdr.e_ident[4] != ELFCLASS32 || ehdr.e_ident[5] != ELFDATA2LSB ||
        ehdr.e_machine != EM_RISCV ||
        ehdr.e_shoff == 0 || ehdr.e_shnum == 0 || ehdr.e_shnum > 64 ||
        ehdr.e_shentsize != sizeof(Elf32_Shdr) || ehdr.e_shstrndx >= ehdr.e_shnum) {
        goto cleanup;
    }

    Elf32_Shdr shstr_hdr;
    if (fseek(fp, (long)(ehdr.e_shoff + (uint32_t)ehdr.e_shstrndx * sizeof(Elf32_Shdr)), SEEK_SET) != 0 ||
        fread(&shstr_hdr, 1, sizeof(shstr_hdr), fp) != sizeof(shstr_hdr) ||
        shstr_hdr.sh_size == 0 || shstr_hdr.sh_size > 4096) {
        goto cleanup;
    }

    shstr = (char *)malloc(shstr_hdr.sh_size + 1);
    if (!shstr) goto cleanup;
    if (fseek(fp, (long)shstr_hdr.sh_offset, SEEK_SET) != 0 ||
        fread(shstr, 1, shstr_hdr.sh_size, fp) != shstr_hdr.sh_size) {
        goto cleanup;
    }
    shstr[shstr_hdr.sh_size] = '\0';

    for (uint16_t i = 0; i < ehdr.e_shnum; i++) {
        Elf32_Shdr sh;
        if (fseek(fp, (long)(ehdr.e_shoff + (uint32_t)i * sizeof(Elf32_Shdr)), SEEK_SET) != 0 ||
            fread(&sh, 1, sizeof(sh), fp) != sizeof(sh)) {
            break;
        }
        if (sh.sh_name < shstr_hdr.sh_size &&
            strcmp(shstr + sh.sh_name, ".folo_meta") == 0 &&
            sh.sh_size >= sizeof(folo_app_meta_t)) {
            folo_app_meta_t meta;
            if (fseek(fp, (long)sh.sh_offset, SEEK_SET) == 0 &&
                fread(&meta, 1, sizeof(meta), fp) == sizeof(meta) &&
                meta.magic == FOLO_APP_META_MAGIC &&
                meta.meta_version == FOLO_APP_META_VERSION) {
                meta.name[sizeof(meta.name) - 1] = '\0';
                *out_meta = meta;
                found = true;
            }
            break;
        }
    }

cleanup:
    free(shstr);
    fclose(fp);
    return found;
}

esp_err_t svc_elf_run_file(const char *path, const folo_host_api_t *host, int *out_ret)
{
    if (!path || !host) return ESP_ERR_INVALID_ARG;
    if (out_ret) *out_ret = -1;

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        ESP_LOGE(TAG, "Cannot open ELF '%s'", path);
        return ESP_ERR_NOT_FOUND;
    }

    Elf32_Ehdr ehdr;
    if (fread(&ehdr, 1, sizeof(ehdr), fp) != sizeof(ehdr)) {
        fclose(fp);
        return ESP_ERR_INVALID_SIZE;
    }

    if (ehdr.e_ident[0] != ELFMAG0 || ehdr.e_ident[1] != ELFMAG1 ||
        ehdr.e_ident[2] != ELFMAG2 || ehdr.e_ident[3] != ELFMAG3 ||
        ehdr.e_ident[4] != ELFCLASS32 || ehdr.e_ident[5] != ELFDATA2LSB ||
        ehdr.e_type != ET_DYN || ehdr.e_machine != EM_RISCV ||
        ehdr.e_phnum == 0 || ehdr.e_phnum > 16 || ehdr.e_phentsize != sizeof(Elf32_Phdr)) {
        ESP_LOGE(TAG, "Invalid ELF32 RISC-V PIE header (type=%u mach=%u phnum=%u)",
                 ehdr.e_type, ehdr.e_machine, ehdr.e_phnum);
        fclose(fp);
        return ESP_ERR_INVALID_ARG;
    }

    Elf32_Phdr *phdrs = (Elf32_Phdr *)malloc(ehdr.e_phnum * sizeof(Elf32_Phdr));
    if (!phdrs) {
        fclose(fp);
        return ESP_ERR_NO_MEM;
    }
    if (fseek(fp, (long)ehdr.e_phoff, SEEK_SET) != 0 ||
        fread(phdrs, sizeof(Elf32_Phdr), ehdr.e_phnum, fp) != ehdr.e_phnum) {
        free(phdrs);
        fclose(fp);
        return ESP_FAIL;
    }

    uint32_t min_vaddr = 0xFFFFFFFFU;
    uint32_t max_vaddr = 0;
    uint32_t dyn_vaddr = 0, dyn_memsz = 0;
    int load_cnt = 0;

    for (int i = 0; i < ehdr.e_phnum; i++) {
        if (phdrs[i].p_type == PT_LOAD && phdrs[i].p_memsz > 0) {
            if (phdrs[i].p_vaddr < min_vaddr) min_vaddr = phdrs[i].p_vaddr;
            uint32_t end = phdrs[i].p_vaddr + phdrs[i].p_memsz;
            if (end > max_vaddr) max_vaddr = end;
            load_cnt++;
        } else if (phdrs[i].p_type == PT_DYNAMIC) {
            dyn_vaddr = phdrs[i].p_vaddr;
            dyn_memsz = phdrs[i].p_memsz;
        }
    }

    if (load_cnt == 0 || max_vaddr <= min_vaddr) {
        ESP_LOGE(TAG, "No PT_LOAD segments in '%s'", path);
        free(phdrs);
        fclose(fp);
        return ESP_ERR_INVALID_ARG;
    }

    uint32_t span = (max_vaddr - min_vaddr + 15U) & ~15U;
    uint32_t free_before = (uint32_t)esp_get_free_heap_size();
    uint32_t max_blk = (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);

    ESP_LOGI(TAG, "Loading '%s': span=%u B (heap free=%u B, max_blk=%u B)",
             path, (unsigned)span, (unsigned)free_before, (unsigned)max_blk);

    uint8_t *seg_dram = (uint8_t *)heap_caps_malloc(span, MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL);
    if (!seg_dram) {
        ESP_LOGE(TAG, "Out of RAM for ELF span=%u B (max_blk=%u B)", (unsigned)span, (unsigned)max_blk);
        free(phdrs);
        fclose(fp);
        return ESP_ERR_NO_MEM;
    }

    uintptr_t dram_addr = (uintptr_t)seg_dram;
    if (dram_addr < SOC_DIRAM_DRAM_LOW || dram_addr + span > SOC_DIRAM_DRAM_HIGH) {
        ESP_LOGE(TAG, "ELF allocation %p outside ESP32-C3 DIRAM!", seg_dram);
        heap_caps_free(seg_dram);
        free(phdrs);
        fclose(fp);
        return ESP_ERR_INVALID_STATE;
    }

    memset(seg_dram, 0, span);

    // Stream PT_LOAD segments directly from SPIFFS into DRAM
    for (int i = 0; i < ehdr.e_phnum; i++) {
        if (phdrs[i].p_type != PT_LOAD || phdrs[i].p_filesz == 0) continue;
        uint32_t dst_off = phdrs[i].p_vaddr - min_vaddr;
        if (dst_off + phdrs[i].p_filesz > span) {
            heap_caps_free(seg_dram);
            free(phdrs);
            fclose(fp);
            return ESP_ERR_INVALID_SIZE;
        }
        if (fseek(fp, (long)phdrs[i].p_offset, SEEK_SET) != 0 ||
            fread(seg_dram + dst_off, 1, phdrs[i].p_filesz, fp) != phdrs[i].p_filesz) {
            ESP_LOGE(TAG, "Failed reading PT_LOAD #%d", i);
            heap_caps_free(seg_dram);
            free(phdrs);
            fclose(fp);
            return ESP_FAIL;
        }
    }
    free(phdrs);
    fclose(fp);

    // ESP32-C3 DIRAM -> IRAM0 executable alias (0x3FC8xxxx -> 0x4038xxxx)
    uintptr_t iram_addr = dram_addr + SOC_I_D_OFFSET;
    uintptr_t load_bias = iram_addr - min_vaddr;

    // Parse PT_DYNAMIC
    uint32_t symtab_va = 0, strtab_va = 0, hash_va = 0;
    uint32_t rela_va = 0, rela_sz = 0, rela_ent = sizeof(Elf32_Rela);
    uint32_t jmprel_va = 0, pltrel_sz = 0;
    uint32_t init_arr_va = 0, init_arr_sz = 0;
    uint32_t fini_arr_va = 0, fini_arr_sz = 0;

    if (dyn_vaddr != 0 && dyn_memsz >= sizeof(Elf32_Dyn) &&
        vaddr_in_span(dyn_vaddr, dyn_memsz, min_vaddr, span)) {
        const Elf32_Dyn *dyn = (const Elf32_Dyn *)(seg_dram + (dyn_vaddr - min_vaddr));
        uint32_t max_dyn = dyn_memsz / sizeof(Elf32_Dyn);
        for (uint32_t i = 0; i < max_dyn && dyn[i].d_tag != DT_NULL; i++) {
            switch (dyn[i].d_tag) {
            case DT_SYMTAB:       symtab_va   = dyn[i].d_val; break;
            case DT_STRTAB:       strtab_va   = dyn[i].d_val; break;
            case DT_HASH:         hash_va     = dyn[i].d_val; break;
            case DT_RELA:         rela_va     = dyn[i].d_val; break;
            case DT_RELASZ:       rela_sz     = dyn[i].d_val; break;
            case DT_RELAENT:      rela_ent    = dyn[i].d_val; break;
            case DT_JMPREL:       jmprel_va   = dyn[i].d_val; break;
            case DT_PLTRELSZ:     pltrel_sz   = dyn[i].d_val; break;
            case DT_INIT_ARRAY:   init_arr_va = dyn[i].d_val; break;
            case DT_INIT_ARRAYSZ: init_arr_sz = dyn[i].d_val; break;
            case DT_FINI_ARRAY:   fini_arr_va = dyn[i].d_val; break;
            case DT_FINI_ARRAYSZ: fini_arr_sz = dyn[i].d_val; break;
            default: break;
            }
        }
    }

    const Elf32_Sym *symtab = (symtab_va && vaddr_in_span(symtab_va, sizeof(Elf32_Sym), min_vaddr, span))
                              ? (const Elf32_Sym *)(seg_dram + (symtab_va - min_vaddr))
                              : NULL;
    const char *strtab = (strtab_va && vaddr_in_span(strtab_va, 1, min_vaddr, span))
                         ? (const char *)(seg_dram + (strtab_va - min_vaddr))
                         : NULL;

    // Apply .rela.dyn and .rela.plt relocations
    esp_err_t err = apply_rela_table(seg_dram, min_vaddr, span, load_bias,
                                     symtab, strtab, rela_va, rela_sz, rela_ent);
    if (err == ESP_OK) {
        err = apply_rela_table(seg_dram, min_vaddr, span, load_bias,
                               symtab, strtab, jmprel_va, pltrel_sz, sizeof(Elf32_Rela));
    }
    if (err != ESP_OK) {
        heap_caps_free(seg_dram);
        return err;
    }

    // Locate entry point: prefer dynamic symbol "folo_app_main", fallback to ehdr.e_entry
    uint32_t entry_va = 0;
    if (hash_va && symtab && strtab && vaddr_in_span(hash_va, 8, min_vaddr, span)) {
        const uint32_t *ht = (const uint32_t *)(seg_dram + (hash_va - min_vaddr));
        uint32_t nchain = ht[1];
        for (uint32_t i = 0; i < nchain; i++) {
            if (symtab[i].st_shndx == SHN_UNDEF) continue;
            const char *sname = strtab + symtab[i].st_name;
            if (strcmp(sname, "folo_app_main") == 0) {
                entry_va = symtab[i].st_value;
                break;
            }
        }
    }
    if (entry_va == 0) entry_va = ehdr.e_entry;

    if (entry_va == 0 || !vaddr_in_span(entry_va, 2, min_vaddr, span)) {
        ESP_LOGE(TAG, "Entry symbol 'folo_app_main' not found in '%s'", path);
        heap_caps_free(seg_dram);
        return ESP_ERR_NOT_FOUND;
    }

    // Flush instruction fetch pipeline before jumping to IRAM0 mirror
    __asm__ volatile("fence rw, rw; fence.i" ::: "memory");

    // Optional .init_array
    if (init_arr_va && init_arr_sz && vaddr_in_span(init_arr_va, init_arr_sz, min_vaddr, span)) {
        uint32_t *fns = (uint32_t *)(seg_dram + (init_arr_va - min_vaddr));
        uint32_t n = init_arr_sz / sizeof(uint32_t);
        for (uint32_t i = 0; i < n; i++) {
            if (fns[i]) ((void (*)(void))(uintptr_t)fns[i])();
        }
    }

    folo_app_entry_fn entry = (folo_app_entry_fn)(load_bias + entry_va);
    ESP_LOGI(TAG, "Running ELF entry=%p (iram=0x%08x, dram=0x%08x, free=%u B)",
             (void *)entry, (unsigned)iram_addr, (unsigned)dram_addr,
             (unsigned)esp_get_free_heap_size());

    int rc = entry(host);
    if (out_ret) *out_ret = rc;

    // Optional .fini_array
    if (fini_arr_va && fini_arr_sz && vaddr_in_span(fini_arr_va, fini_arr_sz, min_vaddr, span)) {
        uint32_t *fns = (uint32_t *)(seg_dram + (fini_arr_va - min_vaddr));
        uint32_t n = fini_arr_sz / sizeof(uint32_t);
        for (int i = (int)n - 1; i >= 0; i--) {
            if (fns[i]) ((void (*)(void))(uintptr_t)fns[i])();
        }
    }

    heap_caps_free(seg_dram);
    ESP_LOGI(TAG, "ELF exited rc=%d (heap free=%u B, delta=%d B)",
             rc, (unsigned)esp_get_free_heap_size(),
             (int)esp_get_free_heap_size() - (int)free_before);
    return ESP_OK;
}
