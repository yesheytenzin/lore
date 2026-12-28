; Scope and definition/reference queries for local variable resolution.

(function_item) @scope
(function_signature) @scope
(block) @scope

(function_item name: (identifier) @definition.function)
(function_signature name: (identifier) @definition.function)
(struct_item name: (identifier) @definition.type)
(enum_item name: (identifier) @definition.type)
(trait_item name: (identifier) @definition.type)
(type_item name: (identifier) @definition.type)
(type_parameter name: (identifier) @definition.type)
(const_item name: (identifier) @definition.constant)
(global_item name: (identifier) @definition.var)
(parameter name: (identifier) @definition.parameter)
(local_declaration name: (identifier) @definition.var)
(for_statement variable: (identifier) @definition.var)

(identifier) @reference
