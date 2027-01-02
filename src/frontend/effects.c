#include "effects.h"

#include <stdio.h>
#include <string.h>

static LangItem *find_kind_item(const LangModule *mod, LangItemKind kind,
                                const char *name) {
  if (mod == NULL || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < mod->n_items; i++) {
    LangItem *it = mod->items[i];
    if (it != NULL && it->kind == kind && it->name != NULL &&
        strcmp(it->name, name) == 0) {
      return it;
    }
  }
  return NULL;
}

static LangItem *find_provider_method(const LangItem *prov,
                                      const char *name) {
  if (prov == NULL || prov->kind != LANG_ITEM_PROVIDER || name == NULL) {
    return NULL;
  }
  for (size_t i = 0; i < prov->as.provider_decl.n_methods; i++) {
    LangItem *m = prov->as.provider_decl.methods[i];
    if (m != NULL && m->kind == LANG_ITEM_FN && m->name != NULL &&
        strcmp(m->name, name) == 0) {
      return m;
    }
  }
  return NULL;
}

static const char *provider_fn_name(LangModule *mod, const char *prov_name,
                                    const char *method_name) {
  if (mod == NULL || prov_name == NULL || method_name == NULL) {
    return NULL;
  }
  static const char prefix[] = "__lang_provider_";
  static const char sep[] = "__";
  size_t n = sizeof(prefix) - 1u + strlen(prov_name) + sizeof(sep) - 1u +
             strlen(method_name);
  char *buf = (char *)lang_arena_alloc(&mod->arena, n + 1u);
  if (buf == NULL) {
    return NULL;
  }
  int w = snprintf(buf, n + 1u, "%s%s%s%s", prefix, prov_name, sep,
                   method_name);
  if (w < 0 || (size_t)w != n) {
    return NULL;
  }
  return buf;
}

/* Return the unique provider bound to `service_name` in a declaration's
 * provide clause, or NULL when absent or ambiguous (diagnosed by sema). */
static LangItem *binding_provider(const LangModule *mod,
                                  const LangEffectProvide *provs,
                                  size_t n_provs, const char *service_name) {
  LangItem *found = NULL;
  size_t matches = 0;
  for (size_t i = 0; i < n_provs; i++) {
    const LangEffectProvide *pv = &provs[i];
    if (!pv->has_provider || pv->service.count != 1u ||
        pv->service.parts == NULL || pv->service.parts[0] == NULL ||
        service_name == NULL ||
        strcmp(pv->service.parts[0], service_name) != 0) {
      continue;
    }
    matches++;
    if (pv->provider.count != 1u || pv->provider.parts == NULL ||
        pv->provider.parts[0] == NULL) {
      return NULL;
    }
    LangItem *prov = find_kind_item(mod, LANG_ITEM_PROVIDER,
                                    pv->provider.parts[0]);
    if (prov == NULL) {
      return NULL;
    }
    if (found != NULL && found != prov) {
      return NULL;
    }
    found = prov;
  }
  return matches == 1u ? found : NULL;
}

static int rewrite_effects_expr(LangModule *mod, const LangEffectProvide *provs,
                                size_t n_provs, LangExpr *e);

static int rewrite_effects_pattern(LangModule *mod,
                                   const LangEffectProvide *provs,
                                   size_t n_provs, LangPattern *pat) {
  if (pat == NULL) {
    return 0;
  }
  for (size_t i = 0; i < pat->n_subpatterns; i++) {
    if (rewrite_effects_pattern(mod, provs, n_provs,
                                &pat->subpatterns[i]) != 0) {
      return 1;
    }
  }
  return 0;
}

static int rewrite_effects_block(LangModule *mod,
                                 const LangEffectProvide *provs,
                                 size_t n_provs, LangBlock *blk) {
  if (blk == NULL) {
    return 0;
  }
  for (size_t i = 0; i < blk->count; i++) {
    LangStmt *st = blk->stmts[i];
    if (st == NULL) {
      continue;
    }
    switch (st->kind) {
      case LANG_STMT_LOCAL:
        if (rewrite_effects_expr(mod, provs, n_provs,
                                 st->as.local.init) != 0) {
          return 1;
        }
        break;
      case LANG_STMT_EXPR:
        if (rewrite_effects_expr(mod, provs, n_provs,
                                 st->as.expr_stmt.expr) != 0) {
          return 1;
        }
        break;
      case LANG_STMT_IF:
        for (LangStmt *cur = st; cur != NULL;
             cur = cur->as.if_stmt.else_if) {
          if (rewrite_effects_expr(mod, provs, n_provs,
                                   cur->as.if_stmt.cond) != 0 ||
              rewrite_effects_block(mod, provs, n_provs,
                                    cur->as.if_stmt.then_block) != 0) {
            return 1;
          }
          if (cur->as.if_stmt.else_if == NULL &&
              rewrite_effects_block(mod, provs, n_provs,
                                    cur->as.if_stmt.else_block) != 0) {
            return 1;
          }
        }
        break;
      case LANG_STMT_WHILE:
        if (rewrite_effects_expr(mod, provs, n_provs,
                                 st->as.while_stmt.cond) != 0 ||
            rewrite_effects_block(mod, provs, n_provs,
                                  st->as.while_stmt.body) != 0) {
          return 1;
        }
        break;
      case LANG_STMT_FOR:
        if (rewrite_effects_expr(mod, provs, n_provs,
                                 st->as.for_stmt.iter) != 0 ||
            rewrite_effects_block(mod, provs, n_provs,
                                  st->as.for_stmt.body) != 0) {
          return 1;
        }
        break;
      case LANG_STMT_LOOP:
        if (rewrite_effects_block(mod, provs, n_provs,
                                  st->as.loop_stmt.body) != 0) {
          return 1;
        }
        break;
      case LANG_STMT_RETURN:
        if (rewrite_effects_expr(mod, provs, n_provs,
                                 st->as.return_stmt.value) != 0) {
          return 1;
        }
        break;
      case LANG_STMT_DEFER:
        if (rewrite_effects_block(mod, provs, n_provs,
                                  st->as.defer_stmt.body) != 0) {
          return 1;
        }
        break;
      case LANG_STMT_UNCHECKED:
        if (rewrite_effects_expr(mod, provs, n_provs,
                                 st->as.unchecked_stmt.requires) != 0 ||
            rewrite_effects_block(mod, provs, n_provs,
                                  st->as.unchecked_stmt.body) != 0) {
          return 1;
        }
        break;
      case LANG_STMT_SCOPE:
        if (rewrite_effects_block(mod, provs, n_provs,
                                  st->as.scope_stmt.body) != 0) {
          return 1;
        }
        break;
      case LANG_STMT_MATCH:
        if (rewrite_effects_expr(mod, provs, n_provs,
                                 st->as.match_stmt.scrutinee) != 0) {
          return 1;
        }
        for (size_t a = 0; a < st->as.match_stmt.n_arms; a++) {
          LangMatchArm *arm = &st->as.match_stmt.arms[a];
          if (rewrite_effects_pattern(mod, provs, n_provs, &arm->pattern) != 0 ||
              rewrite_effects_expr(mod, provs, n_provs, arm->guard) != 0 ||
              rewrite_effects_block(mod, provs, n_provs, arm->block) != 0 ||
              rewrite_effects_expr(mod, provs, n_provs, arm->expr) != 0) {
            return 1;
          }
        }
        break;
      default:
        break;
    }
  }
  return 0;
}

static int rewrite_service_call(LangModule *mod, const LangEffectProvide *provs,
                                size_t n_provs, LangExpr *e) {
  LangExpr *callee = e->as.call.callee;
  if (callee == NULL || callee->kind != LANG_EXPR_PATH ||
      callee->as.path.path.count != 2u ||
      callee->as.path.path.parts == NULL ||
      callee->as.path.path.parts[0] == NULL ||
      callee->as.path.path.parts[1] == NULL) {
    return 0;
  }
  const char *svc_name = callee->as.path.path.parts[0];
  LangItem *svc = find_kind_item(mod, LANG_ITEM_SERVICE, svc_name);
  if (svc == NULL) {
    return 0;
  }
  LangItem *prov = binding_provider(mod, provs, n_provs, svc->name);
  if (prov == NULL) {
    return 0;
  }
  LangItem *method = find_provider_method(prov, callee->as.path.path.parts[1]);
  if (method == NULL) {
    return 0;
  }
  const char *fn_name = provider_fn_name(mod, prov->name, method->name);
  if (fn_name == NULL) {
    return 1;
  }
  callee->kind = LANG_EXPR_IDENT;
  callee->as.ident.name = fn_name;
  return 0;
}

static int rewrite_effects_expr(LangModule *mod, const LangEffectProvide *provs,
                                size_t n_provs, LangExpr *e) {
  if (e == NULL) {
    return 0;
  }
  switch (e->kind) {
    case LANG_EXPR_UNARY:
      return rewrite_effects_expr(mod, provs, n_provs,
                                  e->as.unary.operand);
    case LANG_EXPR_BINARY:
      return rewrite_effects_expr(mod, provs, n_provs,
                                  e->as.binary.lhs) ||
             rewrite_effects_expr(mod, provs, n_provs, e->as.binary.rhs);
    case LANG_EXPR_ASSIGN:
      return rewrite_effects_expr(mod, provs, n_provs,
                                  e->as.assign.target) ||
             rewrite_effects_expr(mod, provs, n_provs, e->as.assign.value);
    case LANG_EXPR_CALL:
      if (rewrite_service_call(mod, provs, n_provs, e) != 0) {
        return 1;
      }
      if (rewrite_effects_expr(mod, provs, n_provs,
                               e->as.call.callee) != 0) {
        return 1;
      }
      for (size_t i = 0; i < e->as.call.n_args; i++) {
        if (rewrite_effects_expr(mod, provs, n_provs,
                                 e->as.call.args[i]) != 0) {
          return 1;
        }
      }
      return 0;
    case LANG_EXPR_INDEX:
      return rewrite_effects_expr(mod, provs, n_provs,
                                  e->as.index.base) ||
             rewrite_effects_expr(mod, provs, n_provs, e->as.index.index);
    case LANG_EXPR_FIELD:
      return rewrite_effects_expr(mod, provs, n_provs, e->as.field.base);
    case LANG_EXPR_ARRAY:
      for (size_t i = 0; i < e->as.array.count; i++) {
        if (rewrite_effects_expr(mod, provs, n_provs,
                                 e->as.array.elems[i]) != 0) {
          return 1;
        }
      }
      return 0;
    case LANG_EXPR_TUPLE:
      for (size_t i = 0; i < e->as.tuple.count; i++) {
        if (rewrite_effects_expr(mod, provs, n_provs,
                                 e->as.tuple.elems[i]) != 0) {
          return 1;
        }
      }
      return 0;
    case LANG_EXPR_BLOCK:
      return rewrite_effects_block(mod, provs, n_provs,
                                   e->as.block.block);
    case LANG_EXPR_CAST:
      return rewrite_effects_expr(mod, provs, n_provs,
                                  e->as.cast.operand);
    case LANG_EXPR_TRY:
      return rewrite_effects_expr(mod, provs, n_provs,
                                  e->as.try_expr.operand);
    case LANG_EXPR_COALESCE:
      return rewrite_effects_expr(mod, provs, n_provs,
                                  e->as.coalesce.lhs) ||
             rewrite_effects_expr(mod, provs, n_provs,
                                  e->as.coalesce.rhs);
    case LANG_EXPR_SPAWN:
      return rewrite_effects_expr(mod, provs, n_provs,
                                  e->as.spawn.delay) ||
             rewrite_effects_expr(mod, provs, n_provs, e->as.spawn.call);
    case LANG_EXPR_TIMER:
      return rewrite_effects_expr(mod, provs, n_provs,
                                  e->as.timer.call);
    case LANG_EXPR_INT:
    case LANG_EXPR_FLOAT:
    case LANG_EXPR_BOOL:
    case LANG_EXPR_STRING:
    case LANG_EXPR_IDENT:
    case LANG_EXPR_PATH:
      return 0;
  }
  return 0;
}

static int rewrite_effects_fn(LangModule *mod, const LangEffectProvide *provs,
                              size_t n_provs, LangBlock *body,
                              const LangContractClause *contracts,
                              size_t n_contracts) {
  for (size_t i = 0; i < n_contracts; i++) {
    if (rewrite_effects_expr(mod, provs, n_provs,
                             contracts[i].expr) != 0) {
      return 1;
    }
  }
  return rewrite_effects_block(mod, provs, n_provs, body);
}

static int append_synthetic_providers(LangModule *mod) {
  size_t extra = 0;
  for (size_t i = 0; i < mod->n_items; i++) {
    LangItem *it = mod->items[i];
    if (it != NULL && it->kind == LANG_ITEM_PROVIDER) {
      extra += it->as.provider_decl.n_methods;
    }
  }
  if (extra == 0) {
    return 0;
  }
  size_t old_n = mod->n_items;
  size_t cap = old_n + extra;
  LangItem **items =
      (LangItem **)lang_arena_alloc(&mod->arena, cap * sizeof(*items));
  if (items == NULL) {
    return 1;
  }
  for (size_t i = 0; i < old_n; i++) {
    items[i] = mod->items[i];
  }
  size_t n = old_n;
  for (size_t i = 0; i < old_n; i++) {
    LangItem *prov = mod->items[i];
    if (prov == NULL || prov->kind != LANG_ITEM_PROVIDER) {
      continue;
    }
    for (size_t m = 0; m < prov->as.provider_decl.n_methods; m++) {
      LangItem *method = prov->as.provider_decl.methods[m];
      if (method == NULL || method->kind != LANG_ITEM_FN ||
          method->name == NULL || prov->name == NULL) {
        continue;
      }
      const char *sname =
          provider_fn_name(mod, prov->name, method->name);
      if (sname == NULL) {
        return 1;
      }
      int exists = 0;
      for (size_t k = 0; k < n; k++) {
        if (items[k] != NULL && items[k]->kind == LANG_ITEM_FN &&
            items[k]->name != NULL && strcmp(items[k]->name, sname) == 0) {
          exists = 1;
          break;
        }
      }
      if (exists) {
        continue;
      }
      LangItem *fn = (LangItem *)lang_arena_alloc(&mod->arena, sizeof(*fn));
      if (fn == NULL) {
        return 1;
      }
      *fn = *method;
      fn->kind = LANG_ITEM_FN;
      fn->name = sname;
      fn->is_pub = 0;
      fn->is_mono_instance = 0;
      items[n++] = fn;
    }
  }
  mod->items = items;
  mod->n_items = n;
  return 0;
}

int lang_effects_prepare(LangModule *mod, LangDiag *diag) {
  if (mod == NULL || mod->effects_prepared) {
    return 0;
  }
  if (append_synthetic_providers(mod) != 0) {
    if (diag != NULL) {
      LangSpan sp;
      memset(&sp, 0, sizeof(sp));
      sp.line = 1;
      sp.column = 1;
      sp.end_line = 1;
      sp.end_column = 2;
      (void)lang_diag_set(diag, "E0001", mod->path != NULL ? mod->path : "<input>",
                          sp, "out of memory preparing effect providers");
    }
    return 1;
  }
  /* Snapshot the source-item range so synthetic provider functions appended
   * above are not treated as declarations with their own provide clauses. */
  size_t n_source = mod->n_items;
  for (size_t i = 0; i < mod->n_items; i++) {
    LangItem *it = mod->items[i];
    if (it == NULL) {
      continue;
    }
    if (it->kind == LANG_ITEM_FN) {
      if (rewrite_effects_fn(mod, it->as.fn.provides, it->as.fn.n_provides,
                             it->as.fn.body, it->as.fn.contracts,
                             it->as.fn.n_contracts) != 0) {
        return 1;
      }
    } else if (it->kind == LANG_ITEM_TEST) {
      if (rewrite_effects_fn(mod, it->as.test_decl.provides,
                             it->as.test_decl.n_provides,
                             it->as.test_decl.body, NULL, 0) != 0) {
        return 1;
      }
    }
  }
  (void)n_source;
  mod->effects_prepared = 1;
  return 0;
}
