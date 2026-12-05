(define (none-block? node)
  (and (node-is? node 'Block)
       (null? (node-field node 'statements))
       (node-is? (node-field node 'result) 'NoneLit)))

(make-rule! 'prefer-when '(IfExpr) 'syntax
  (lambda (expr)
      ; (print! "Hello World")
    (let ((cond-node (node-field expr 'condition))
          (then-node (node-field expr 'then_branch))
          (else-node (node-field expr 'else_branch)))
      (when (and else-node (none-block? else-node))
        (let* ((full-span (node-span expr))
               (replacement (fmt "when {} {}"
                                 (span-text (node-span cond-node))
                                 (span-text (node-span then-node)))))
          (emit-warning!
            'PreferWhen
            full-span
            "`if` with an `else { None }` branch can be simplified to `when`"
            "unnecessary `else { None }`"
            `((help "replace with `when`"))))))))
