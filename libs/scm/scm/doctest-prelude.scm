(define (assert-equal? a b . msg)
  (assert (equal? a b) (if (null? msg) '() (car msg))))
