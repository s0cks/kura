;; ---- List & Set Helpers -------------------------------------------------
(define (member item lst)
  (cond
    ((null? lst) #f)
    ((equal? item (car lst)) lst)
    (else (member item (cdr lst)))))

(define (for-each fn lst)
  (unless (null? lst)
    (fn (car lst))
    (for-each fn (cdr lst))))

(define (fold-left fn acc lst)
  (if (null? lst)
      acc
      (fold-left fn (fn acc (car lst)) (cdr lst))))

;; ---- AST & Diagnostic Helpers -------------------------------------------
(define (node-is? node kind)
  (and node (eq? (node-kind node) kind)))

(define (node-name node field)
  (node-field node field))

(define (emit-warning! code span msg label . extras)
  (emit-diag-impl! 'warning code span msg label
                   (if (null? extras) '() (car extras))))

(define (emit-error! code span msg label . extras)
  (emit-diag-impl! 'error code span msg label
                   (if (null? extras) '() (car extras))))

(define (emit-style! code span msg label . extras)
  (emit-diag-impl! 'style code span msg label
                   (if (null? extras) '() (car extras))))

;; ---- Pattern Binding Extraction -----------------------------------------
(define (collect-pattern-names pat acc)
  (if (not pat)
      acc
      (let* ((acc1
              (case (node-kind pat)
                ((BindingPattern)
                 (let ((n (node-name pat 'name)))
                   (if n (cons n acc) acc)))
                ((FieldPattern)
                 (let ((n (node-name pat 'name)))
                   (if (and n (not (node-field pat 'pattern)))
                       (cons n acc)
                       acc)))
                ((RecordPattern)
                 (let ((r (node-name pat 'rest)))
                   (if (and (node-field pat 'has_rest) r)
                       (cons r acc)
                       acc)))
                ((TuplePattern)
                 (let ((r (node-name pat 'rest)))
                   (if (and (>= (node-field pat 'rest_index) 0) r)
                       (cons r acc)
                       acc)))
                (else acc))))
        (fold-left (lambda (st child) (collect-pattern-names child st))
                   acc1
                   (node-children pat)))))

;; ---- Lexical Scope Walker -----------------------------------------------
(define (walk-with-lexical-scopes root visitor)
  (define (step node shadowed)
    (when node
      (let ((recurse (lambda (child s) (step child s)))
            (recurse-children
              (lambda (n s)
                (for-each (lambda (c) (step c s)) (node-children n)))))
        (visitor node shadowed recurse recurse-children))))
  (step root '()))

(define (propagate-lexical-scope node shadowed recurse recurse-children)
  (case (node-kind node)
    ((FnDecl)
     (let ((s1 (fold-left
                 (lambda (acc p)
                   (let* ((acc2 (collect-pattern-names (node-field p 'pattern) acc))
                          (pname (node-name p 'name)))
                     (if pname (cons pname acc2) acc2)))
                 shadowed
                 (node-field node 'params))))
       (recurse (node-field node 'body) s1)))

    ((Block)
     (let ((s1 (fold-left
                 (lambda (acc stmt)
                   (if (node-is? stmt 'Binding)
                       (begin
                         (recurse (node-field stmt 'value) acc)
                         (if (node-field stmt 'is_let)
                             (let ((pat (node-field stmt 'pattern))
                                   (bname (node-name stmt 'name)))
                               (cond
                                 (pat (collect-pattern-names pat acc))
                                 (bname (cons bname acc))
                                 (else acc)))
                             acc))
                       (begin
                         (recurse stmt acc)
                         acc)))
                 shadowed
                 (node-field node 'statements))))
       (recurse (node-field node 'result) s1)))

    ((Lambda)
     (let* ((s1 (fold-left (lambda (acc n) (if n (cons n acc) acc))
                           shadowed
                           (node-field node 'params)))
            (s2 (fold-left (lambda (acc pat) (collect-pattern-names pat acc))
                           s1
                           (node-field node 'param_patterns))))
       (recurse (node-field node 'body) s2)))

    ((ForExpr)
     (recurse (node-field node 'iterable) shadowed)
     (let* ((first (node-name node 'first))
            (s1 (if (and first (not (equal? first "_"))) (cons first shadowed) shadowed))
            (s2 (collect-pattern-names (node-field node 'second) s1))
            (s3 (if (node-field node 'has_fold)
                    (begin
                      (recurse (node-field node 'initial) s2)
                      (let ((acc-name (node-name node 'accumulator)))
                        (if acc-name (cons acc-name s2) s2)))
                    s2)))
       (recurse (node-field node 'guard) s3)
       (recurse (node-field node 'body) s3)))

    ((MatchArm)
     (let ((s1 (collect-pattern-names (node-field node 'pattern) shadowed)))
       (recurse (node-field node 'guard) s1)
       (recurse (node-field node 'body) s1)))

    (else (recurse-children node shadowed))))
