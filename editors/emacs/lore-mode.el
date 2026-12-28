;;; lore-mode.el --- Major mode for Lore source files -*- lexical-binding: t; -*-

;; Minimal source-only Emacs package for Lore: syntax highlighting and
;; indentation for .lore files. Wire the language server from README.md with
;; Eglot (`lore lsp --stdio`); formatting via LSP uses lore.fmt.toml.

(defconst lore-keywords
  '("import" "const" "struct" "enum" "extern" "if" "else" "while" "for"
    "loop" "do" "match" "return" "break" "continue" "spawn" "async" "scope" "select" "as" "mut"
    "requires" "ensures" "invariant" "decreases" "drop" "unchecked"
    "goto" "trait" "impl" "fn" "throw" "try" "catch" "pub")
  "Lore reserved keywords.")

(defconst lore-types
  '("void" "bool" "i8" "i32" "i64" "u8" "u32" "u64" "f32" "f64" "str" "chan"
    "mutex" "atomic")
  "Lore built-in type keywords.")

(defconst lore-predeclared-types
  '("Thread" "buf" "Option" "Result")
  "Lore predeclared type names.")

(defconst lore-constants
  '("true" "false")
  "Lore boolean literal constants.")

(defconst lore-operators
  '("<<=" ">>=" "->" "<<" ">>" "<=" ">=" "==" "!=" "&&" "||" "+=" "-=" "*="
    "/=" "%=" "&=" "|=" "^=" "=>" "?" "@")
  "Multi-character Lore operators.")

(defface lore-operator-face
  '((t :inherit font-lock-builtin-face))
  "Face for Lore operators.")

(defvar lore-mode-syntax-table
  (let ((table (make-syntax-table)))
    (modify-syntax-entry ?_ "_" table)
    (modify-syntax-entry ?/ ". 124b" table)
    (modify-syntax-entry ?* ". 23" table)
    (modify-syntax-entry ?\n "> b" table)
    (modify-syntax-entry ?\" "\"" table)
    (modify-syntax-entry ?{ "(}" table)
    (modify-syntax-entry ?} "){" table)
    (modify-syntax-entry ?\[ "(]" table)
    (modify-syntax-entry ?\] ")[" table)
    table)
  "Syntax table for `lore-mode'.")

(defconst lore-font-lock-keywords
  (list
   (cons (regexp-opt lore-keywords 'words) 'font-lock-keyword-face)
   (cons (regexp-opt lore-types 'words) 'font-lock-type-face)
   (cons (regexp-opt lore-predeclared-types 'words) 'font-lock-type-face)
   (cons (regexp-opt lore-constants 'words) 'font-lock-constant-face)
   (cons "@[A-Za-z_][A-Za-z0-9_]*" 'font-lock-preprocessor-face)
   (cons
    "\\b\\(?:[0-9][0-9_]*\\.[0-9][0-9_]*\\(?:[eE][+-]?[0-9][0-9_]*\\)?\\|[0-9][0-9_]*[eE][+-]?[0-9][0-9_]*\\)\\b"
    'font-lock-constant-face)
   (cons "\\b[0-9][0-9_]*\\b" 'font-lock-constant-face)
   (cons
    (concat "\\b\\([A-Za-z_][A-Za-z0-9_]*\\)\\s-*:[ \t]*"
            "\\(?:while\\|for\\|loop\\|do\\|goto\\)\\b")
    '(1 font-lock-constant-face))
   (cons "\\b\\([A-Za-z_][A-Za-z0-9_]*\\)\\s-*("
         '(1 font-lock-function-name-face))
   (cons (regexp-opt lore-operators t) 'lore-operator-face)
   (cons "[+*/%&|^~!<>=:-]" 'lore-operator-face))
  "Font-lock rules for `lore-mode'.")

(defun lore-indent-line ()
  "Indent the current Lore line to its enclosing brace depth."
  (interactive)
  (let* ((pos (- (point-max) (point)))
         (indent
          (save-excursion
            (beginning-of-line)
            (let ((depth (car (syntax-ppss (line-beginning-position)))))
              (when (looking-at "[ \t]*}")
                (setq depth (max 0 (1- depth))))
              (* 4 depth)))))
    (indent-line-to indent)
    (when (> (- (point-max) (point)) pos)
      (goto-char (- (point-max) pos)))))

;;;###autoload
(define-derived-mode lore-mode prog-mode "Lore"
  "Major mode for editing Lore source files."
  (setq-local comment-start "// ")
  (setq-local comment-end "")
  (setq-local comment-start-skip "//+\\s-*")
  (setq-local indent-tabs-mode nil)
  (setq-local tab-width 4)
  (setq-local standard-indent 4)
  (set-syntax-table lore-mode-syntax-table)
  (setq-local font-lock-defaults '(lore-font-lock-keywords))
  (setq-local indent-line-function #'lore-indent-line))

;;;###autoload
(add-to-list 'auto-mode-alist '("\\.lore\\'" . lore-mode))

(provide 'lore-mode)
;;; lore-mode.el ends here
