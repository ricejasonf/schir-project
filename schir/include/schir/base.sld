(import (schir builtins))

(define-library (schir base)
  (import (schir builtins)
          (schir base r7rs-syntax)
          (schir base list)
          (schir base int)
          (schir base record))
  (begin
    ; No place else to put this
    (define (not x)
      (if (eq? x #f)
        #t #f))

    (define (string-join List Delim)
      (cond
        ((null? List)
         "")
        ((and (pair? List) (null? (cdr List)))
         (car List))
        ((and (pair? List) (pair? (cdr List)))
         (string-append (car List)
                        Delim
                        (string-join (cdr List) Delim)))
        ((pair? List)
         (error "expecting proper list: {}" List))))

    ; Placeholder implementation based on R7RS
    (define-syntax define-values
      (syntax-rules ()
        ((define-values (varI ...) expr)
         (begin
           (define Hidden
             (call-with-values (lambda () expr)
                               (lambda (varI ...) (list varI ...))))
           (define varI
             (let ((v (car Hidden)))
               (set! Hidden (cdr Hidden))
               v)) ...))
        ((define-values (varI ... . varN) expr)
         (begin
           (define Hidden
             (call-with-values (lambda () expr)
                               (lambda (varI ... . varN)
                                 (list varI ... varN))))
           (define varI
             (let ((v (car Hidden)))
               (set! Hidden (cdr Hidden))
               v)) ...
           (define varN
             (let ((v (car Hidden)))
               (set! Hidden '())
               v))))
        ((define-values varN expr)
         (define varN
           (call-with-values (lambda () expr)
                             list)))))
    (define-syntax assert
      (syntax-rules ()
        ((assert Cond ErrorNoteN ...)
         (unless Cond
           (error "assertion failed: {}"
                  (quote Cond)
                  ErrorNoteN ...)))))

    (define-syntax assert-equal
      (syntax-rules ()
        ((assert-equal A B)
         (let ((A_val A)
               (B_val B))
           (assert (equal? A_val B_val)
             (error-note "{} does not equal {}"
                         A_val B_val))))))
    ) ; end of begin
  (export
    assert assert-equal
    define
    define-syntax
    define-values
    if
    lambda
    case-lambda
    quasiquote
    quote
    set!
    syntax-rules
    syntax-error
    begin
    cond-expand
    define-library
    export
    include
    include-ci
    include-library-declarations
    source-loc
    source-loc-valid
    dump-source-loc
    current-source-loc
    parse-source-file
    +
    -
    /
    *
    < <= > >=
    positive? zero?
    range
    apply
    append
    call-with-values
    call/cc
    car
    cdr
    cons
    source-cons
    dump
    dynamic-wind
    eq?
    equal?
    eqv?
    error
    error-with-loc
    error-note
    report-error
    error-object?
    error-object-message
    error-object-irritants
    length
    list make-list list-set! list-ref
    vector make-vector vector-length vector-set!  vector-ref
    number->string
    raise
    raise-continuable
    string-append
    string-copy
    string->symbol
    symbol->string
    string-ref
    string-length
    string-join
    format-string
    values
    with-exception-handler
    write
    newline

    not

    ; (schir base r7rs-syntax)
    let let* letrec letrec*
    cond case
    and or when unless
    do
    guard

    ; (schir base list)
    caar cadr cdar cddr
    caaar caadr cadar caddr
    cdaar cdadr cddar cdddr
    member memq memv
    assoc assq assv
    reverse map for-each
    every any
    vector->list list->vector

    ; (schir base record)
    define-record-type

    ; eval stuff
    compile
    eval
    op-eval

    ; Type predicates
    boolean?
    bytevector?
    char?
    eof-object?
    null?
    number?
    exact-integer?
    flonum?
    pair?
    port?
    procedure?
    string?
    symbol?
    vector?

    ; Extended types
    mlir-operation?
    source-value?

    ; Plugin stuff
    load-plugin
    load-builtin
    define-binding
    )
)
