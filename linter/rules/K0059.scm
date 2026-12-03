;; code: K0059

(define (unwrap-paren node)
  (if (node-is? node 'Paren)
      (unwrap-paren (node-field node 'inner))
      node))

(define (todo-body? node)
  (cond
    ((not node) #f)
    ((node-is? node 'TodoExpr) #t)
    ((node-is? node 'Block)
     (and (null? (node-field node 'statements))
          (node-is? (node-field node 'result) 'TodoExpr)))
    (else #f)))

(define (collect-todo-fns mod)
  (let ((fns (make-table)))
    (for-each
      (lambda (item)
        (when (and (node-is? item 'FnDecl)
                   (not (node-missing? item 'name))
                   (todo-body? (node-field item 'body)))
          (table-set! fns (node-name item 'name) (node-name-span item 'name))))
      (node-field mod 'items))
    fns))

(make-rule! 'called-todo-fn '(Module)
  (lambda (mod)
    (let ((todo-fns (collect-todo-fns mod)))
      (unless (table-empty? todo-fns)
        (walk-with-lexical-scopes mod
          (lambda (node shadowed recurse recurse-children)
            (define (check-ref ref span is-call?)
              (let ((name (and (node-is? ref 'VarRef)
                               (not (node-missing? ref 'name))
                               (node-name ref 'name))))
                (when (and name (not (member name shadowed)) (table-has? todo-fns name))
                  (emit-warning!
                    'CalledTodoFn span
                    (if is-call?
                        (fmt "call to unimplemented function `{}`" name)
                        (fmt "reference to unimplemented function `{}`" name))
                    (if is-call? "this function body is `???`" "this function value is `???`")
                    `((label ,(table-ref todo-fns name) ,(fmt "`{}` is marked as `???` here" name))
                      (help ,(if is-call?
                                 (fmt "implement `{}` before calling it, or mark the caller with `???`" name)
                                 (fmt "implement `{}` before passing or referencing it" name))))))))

            (case (node-kind node)
              ((Call)
               (let ((callee (unwrap-paren (node-field node 'callee))))
                 (if (node-is? callee 'VarRef)
                     (check-ref callee (node-span node) #t)
                     (recurse callee shadowed)))
               (for-each (lambda (a) (recurse a shadowed)) (node-field node 'args)))

              ((Pipe)
               (recurse (node-field node 'lhs) shadowed)
               (let ((callee (unwrap-paren (node-field node 'callee))))
                 (if (node-is? callee 'VarRef)
                     (check-ref callee (node-span node) #t)
                     (recurse callee shadowed)))
               (for-each (lambda (a) (recurse a shadowed)) (node-field node 'args))
               (recurse (node-field node 'stage) shadowed))

              ((PipeBack)
               (let ((fn (unwrap-paren (node-field node 'function))))
                 (if (node-is? fn 'VarRef)
                     (check-ref fn (node-span node) #t)
                     (recurse fn shadowed)))
               (recurse (node-field node 'argument) shadowed))

              ((Arg)
               (if (eq? (node-field node 'form) 'kPun)
                   (check-ref (node-field node 'value) (node-span node) #f)
                   (recurse (node-field node 'value) shadowed)))

              ((VarRef)
               (check-ref node (node-span node) #f))

              (else (propagate-lexical-scope node shadowed recurse recurse-children)))))))))
