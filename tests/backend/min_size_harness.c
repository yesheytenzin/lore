/* End-to-end harness for the IR-level --min-size pass.
 *
 * Usage:
 *   min_size_harness stats       <in.lore> [min_size] [opt]
 *   min_size_harness emit-asm    <in.lore> [min_size] [opt]
 *   min_size_harness emit-exe    <in.lore> <out> [min_size] [opt]
 *   min_size_harness emit-exe-min <in.lore> <out> [min_size] [opt]
 *
 * The source is lowered and verified, optionally optimised, optionally run
 * through lang_ir_min_size_module(), verified again, and then consumed by the
 * direct x86-64 backend. `stats` prints a single key=value line so tests can
 * assert the reported function/string/global/instruction reductions.
 */
#include "backend/direct_x64.h"
#include "frontend/frontend.h"
#include "frontend/loader.h"
#include "ir/ir.h"
#include "ir/min_size.h"
#include "ir/optimize.h"
#include "ir/verify.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int read_file(const char *path, char **out, size_t *out_len) {
  FILE *f = fopen(path, "rb");
  if (f == NULL) {
    fprintf(stderr, "min_size_harness: cannot open '%s'\n", path);
    return 1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return 1;
  }
  long sz = ftell(f);
  if (sz < 0) {
    fclose(f);
    return 1;
  }
  if (fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return 1;
  }
  size_t len = (size_t)sz;
  char *buf = (char *)malloc(len + 1u);
  if (buf == NULL) {
    fclose(f);
    return 1;
  }
  if (len > 0 && fread(buf, 1, len, f) != len) {
    free(buf);
    fclose(f);
    return 1;
  }
  fclose(f);
  buf[len] = '\0';
  *out = buf;
  *out_len = len;
  return 0;
}

static int write_file(const char *path, const uint8_t *data, size_t len) {
  FILE *f = fopen(path, "wb");
  if (f == NULL) {
    fprintf(stderr, "min_size_harness: cannot create '%s'\n", path);
    return 1;
  }
  if (len > 0 && fwrite(data, 1, len, f) != len) {
    fclose(f);
    return 1;
  }
  return fclose(f) == 0 ? 0 : 1;
}

static int compile_ir(const char *path, int run_min_size, int opt,
                      LangIrModule **out_ir, LangIrMinSizeStats *out_stats) {
  *out_ir = NULL;
  lang_ir_min_size_stats_init(out_stats);
  char *src = NULL;
  size_t src_len = 0;
  if (read_file(path, &src, &src_len) != 0) {
    return 2;
  }
  LangDiag diag;
  lang_diag_init(&diag);
  LangProgram *prog = NULL;
  if (lang_program_load_source(path, src, src_len, &prog, &diag) != 0) {
    lang_diag_render_human(stderr, &diag, src, src_len);
    free(src);
    return 1;
  }
  LangModule *mod = lang_program_module(prog);
  if (lang_ir_inject_builtins(mod) != 0) {
    fprintf(stderr, "min_size_harness: failed to inject builtins\n");
    lang_program_free(prog);
    free(src);
    return 1;
  }
  if (lang_check_module(mod, &diag) != 0) {
    lang_diag_render_human(stderr, &diag, src, src_len);
    lang_program_free(prog);
    free(src);
    return 1;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  LangIrModule *irm = NULL;
  if (lang_ir_lower_module(mod, src, src_len, &irm, &issues) != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    lang_program_free(prog);
    free(src);
    return 1;
  }
  lang_program_free(prog);
  free(src);
  lang_ir_issues_init(&issues);
  if (lang_ir_verify_module(irm, &issues) != 0) {
    lang_ir_issues_print(stderr, &issues, path, 0);
    lang_ir_issues_free(&issues);
    lang_ir_module_free(irm);
    return 1;
  }
  if (opt >= 1) {
    if (lang_ir_optimize_module(irm, opt, &issues) != 0) {
      lang_ir_issues_print(stderr, &issues, path, 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
  }
  if (run_min_size) {
    if (lang_ir_min_size_module(irm, out_stats, &issues) != 0) {
      lang_ir_issues_print(stderr, &issues, path, 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
    if (lang_ir_verify_module(irm, &issues) != 0) {
      lang_ir_issues_print(stderr, &issues, path, 0);
      lang_ir_issues_free(&issues);
      lang_ir_module_free(irm);
      return 1;
    }
  }
  lang_ir_issues_free(&issues);
  *out_ir = irm;
  return 0;
}

static void print_size_stats(const DirectX64SizeStats *st) {
  printf("input_functions=%zu output_functions=%zu dead_functions=%zu "
         "folded_functions=%zu input_constants=%zu output_constants=%zu "
         "dead_constants=%zu merged_constants=%zu input_code_bytes=%zu "
         "input_data_bytes=%zu live_code_bytes=%zu live_data_bytes=%zu "
         "dead_bytes=%zu icf_saved_bytes=%zu merged_saved_bytes=%zu "
         "gross_saved_bytes=%zu output_code_bytes=%zu "
         "output_rodata_bytes=%zu output_data_bytes=%zu "
         "output_payload_bytes=%zu output_image_bytes=%zu "
         "outlined_trap_functions=%zu outlined_trap_bytes=%zu "
         "proof_checks_elided=%zu isel_peepholes=%zu "
         "isel_peephole_saved_bytes=%zu loops_vectorized=%zu "
         "vector_packed_elements=%zu vector_tail_elements=%zu "
         "vector_loop_bytes=%zu vector_avx2_loops=%zu "
         "vector_avx2_packed_elements=%zu vector_avx2_loop_bytes=%zu "
         "vector_reduction_loops=%zu vector_reduction_elements=%zu\n",
         st->input_functions, st->output_functions, st->dead_functions,
         st->folded_functions, st->input_constants, st->output_constants,
         st->dead_constants, st->merged_constants, st->input_code_bytes,
         st->input_data_bytes, st->live_code_bytes, st->live_data_bytes,
         st->dead_bytes, st->icf_saved_bytes, st->merged_saved_bytes,
         st->gross_saved_bytes, st->output_code_bytes,
         st->output_rodata_bytes, st->output_data_bytes,
         st->output_payload_bytes, st->output_image_bytes,
         st->outlined_trap_functions, st->outlined_trap_bytes,
         st->proof_checks_elided, st->isel_peepholes,
         st->isel_peephole_saved_bytes, st->loops_vectorized,
         st->vector_packed_elements, st->vector_tail_elements,
         st->vector_loop_bytes, st->vector_avx2_loops,
         st->vector_avx2_packed_elements, st->vector_avx2_loop_bytes,
         st->vector_reduction_loops, st->vector_reduction_elements);
}

static void print_stats(const LangIrMinSizeStats *st) {
  printf("functions_before=%zu functions_after=%zu functions_removed=%zu "
         "functions_dead=%zu functions_folded=%zu "
         "globals_before=%zu globals_after=%zu globals_removed=%zu "
         "dead_global_stores=%zu "
         "strings_before=%zu strings_after=%zu strings_removed=%zu "
         "strings_dead=%zu strings_deduped=%zu "
         "types_before=%zu types_after=%zu types_removed=%zu "
         "locals_before=%zu locals_after=%zu locals_removed=%zu "
         "instrs_before=%zu instrs_after=%zu instrs_removed=%zu "
         "instrs_added=%zu branches_inverted=%zu cold_blocks_moved=%zu "
         "cold_branch_inversions=%zu cold_instrs_moved=%zu "
         "jumps_threaded=%zu jumps_removed=%zu "
         "conditionals_folded=%zu peepholes_applied=%zu "
         "peephole_estimated_bytes_saved=%zu\n",
         st->functions_before, st->functions_after, st->functions_removed,
         st->functions_dead, st->functions_folded, st->globals_before,
         st->globals_after, st->globals_removed, st->dead_global_stores,
         st->strings_before, st->strings_after, st->strings_removed,
         st->strings_dead, st->strings_deduped, st->types_before,
         st->types_after, st->types_removed, st->locals_before,
         st->locals_after, st->locals_removed, st->instrs_before,
         st->instrs_after, st->instrs_removed, st->instrs_added,
         st->branches_inverted, st->cold_blocks_moved,
         st->cold_branch_inversions, st->cold_instrs_moved,
         st->jumps_threaded, st->jumps_removed,
         st->conditionals_folded, st->peepholes_applied,
         st->peephole_estimated_bytes_saved);
}

int main(int argc, char **argv) {
  if (argc < 3) {
    fprintf(stderr,
            "usage: min_size_harness stats <in> [min] [opt] | "
            "emit-asm <in> [min] [opt] | emit-exe <in> <out> [min] [opt] | "
            "emit-exe-min <in> <out> [min] [opt]\n");
    return 2;
  }
  const char *cmd = argv[1];
  const char *in = argv[2];
  const char *out_path = NULL;
  int arg_base = 3;
  if (strcmp(cmd, "emit-exe") == 0 ||
      strcmp(cmd, "emit-exe-min") == 0) {
    if (argc < 4) {
      return 2;
    }
    out_path = argv[3];
    arg_base = 4;
  } else if (strcmp(cmd, "stats") != 0 && strcmp(cmd, "emit-asm") != 0) {
    fprintf(stderr, "min_size_harness: unknown command '%s'\n", cmd);
    return 2;
  }
  int run_min_size = argc > arg_base ? atoi(argv[arg_base]) : 0;
  int opt = argc > arg_base + 1 ? atoi(argv[arg_base + 1]) : 0;

  LangIrModule *irm = NULL;
  LangIrMinSizeStats st;
  int rc = compile_ir(in, run_min_size, opt, &irm, &st);
  if (rc != 0) {
    return rc;
  }
  LangIrIssueList issues;
  lang_ir_issues_init(&issues);
  int erc = 0;
  if (strcmp(cmd, "stats") == 0) {
    print_stats(&st);
  } else if (strcmp(cmd, "emit-asm") == 0) {
    erc = direct_x64_emit_asm(irm, stdout, &issues);
  } else if (strcmp(cmd, "emit-exe-min") == 0) {
    uint8_t *buf = NULL;
    size_t len = 0;
    DirectX64SizeStats sst;
    memset(&sst, 0, sizeof(sst));
    erc = direct_x64_emit_executable_min_size_ex(irm, &buf, &len, &issues,
                                                 &sst);
    if (erc == 0) {
      erc = write_file(out_path, buf, len);
      if (erc == 0) {
        print_size_stats(&sst);
      }
    }
    direct_x64_free(buf);
  } else {
    uint8_t *buf = NULL;
    size_t len = 0;
    erc = direct_x64_emit_executable(irm, &buf, &len, &issues);
    if (erc == 0) {
      erc = write_file(out_path, buf, len);
    }
    direct_x64_free(buf);
  }
  if (erc != 0) {
    lang_ir_issues_print(stderr, &issues, in, 0);
  }
  lang_ir_issues_free(&issues);
  lang_ir_module_free(irm);
  return erc == 0 ? 0 : 1;
}
