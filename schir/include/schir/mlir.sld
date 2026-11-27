(import (schir builtins))

(define-library (schir mlir)
  (export
    create-op
    create-op*
    with-module-builder
    ; (schir mlir builtins)
    create-top-module
    old-create-op
    current-builder
    set-pass-debug-mode
    get-region
    entry-block
    add-argument
    result-values
    result
    at-block-begin
    at-block-end
    block-op
    op-next
    parent-op
    set-insertion-point
    set-insertion-after
    type
    get-type
    %function-type
    function-type-results
    function-type-inputs
    attr
    type-attr
    value-attr
    unit-attr
    string-attr
    flat-symbolref-attr
    float-attr
    with-new-context
    with-builder
    load-dialect
    verify
    module-lookup
    copy-op
    value?
    type?
    )
  (import (schir base)
          (schir mlir builtins))
  (begin
    ;; A UserFn of #f leaves the region empty (ie no blocks.)
    (define (init-regions Op BlockArgLocList BlockArgTypesList UserFns)
      (define Is (range (length BlockArgTypesList)))
      (define (InitRegion RegionIndex BlockArgTypes BlockArgLocs UserFn)
        (if UserFn
          (with-builder
            (lambda ()
              (define Region (get-region Op RegionIndex))
              (define Block (entry-block Region))
              (define Args
                (let ()
                  (define (Proc BlockArgType BlockArgLoc)
                    (add-argument Block BlockArgType BlockArgLoc))
                  (map Proc BlockArgTypes BlockArgLocs)))
              (at-block-begin Block)
              (apply UserFn Args)))))
      (map InitRegion Is BlockArgTypesList BlockArgLocList UserFns))

    ;; Create the function that populates a region or #f
    ;; if the region should be left empty.
    (define-syntax region-fn
      (syntax-rules ()
        ((region-fn ()) #f)
        ((region-fn (BlockArg ...) RegionBody1 RegionBodyN ...)
         (lambda (BlockArg ...) RegionBody1 RegionBodyN ...))))

    (define-syntax create-op
      (syntax-rules (: loc: attributes: operands: result-types: region:)
        ((create-op Name
                    (loc: Loc)
                    (operands: Operands ...)
                    (attributes: (AttrName Attr) ...))
         (%create-op
           Name
           (source-loc Loc (syntax-source-loc Name))
           #((list 'AttrName Attr) ...)
           #(Operands ...)
           0 ; Regions
           '() ; ResultTypes
           #() ; Successors
           ))
        ((create-op Name
                    (loc: Loc)
                    (operands: Operands ...)
                    (attributes: (AttrName Attr) ...)
                    (result-types: ResultTypes ...)
                    (region: RegionName ((BlockArg : BlockArgType) ...)
                             RegionBody ...) ...)
         (let ((Op (%create-op
                     Name
                     (source-loc Loc (syntax-source-loc Name))
                     #((list 'AttrName Attr) ...)
                     #(Operands ...)
                     (length '(RegionName ...))
                     #(ResultTypes ...)
                     #() ; Successors
                     ))
               (BlockArgLocList
                 (list (list (syntax-source-loc BlockArg) ...) ...))
               (BlockArgTypesList (list (list BlockArgType ...) ...))
               (UserFns (list (region-fn (BlockArg ...)
                                         RegionBody ...) ...)))
           (init-regions Op BlockArgLocList BlockArgTypesList UserFns)
           Op))
        ))

    ;; Create an operation (as a procedure.)
    ;;  Attrs - list of (AttrName Attr)
    ;;  Operands - list of values
    ;;  ResultTypes - list of types or #f to infer them
    ;;  Regions - list with elements that are
    ;;      (BlockArgTypes BodyProc) to call BodyProc with the block arguments
    ;;      or #f to leave the region empty (ie no blocks.)
    (define (create-op* Name Loc Attrs Operands ResultTypes Regions)
      (define (List? X) (or (null? X) (pair? X)))
      (define (CheckList What X)
        (unless (List? X)
          (error "expecting list of {}: {}" What X)))
      (define (Pair2? X)
        (and (pair? X) (pair? (cdr X)) (null? (cddr X))))
      (CheckList "attributes" Attrs)
      (for-each
        (lambda (A)
          (unless (Pair2? A)
            (error "expecting (AttrName Attr): {}" A)))
        Attrs)
      (CheckList "operands" Operands)
      (when ResultTypes (CheckList "result types" ResultTypes))
      (CheckList "regions" Regions)
      (for-each
        (lambda (R)
          (unless (or (not R)
                      (and (Pair2? R) (List? (car R)) (procedure? (cadr R))))
            (error "expecting #f or (BlockArgTypes BodyProc) for region: {}"
                   R)))
        Regions)
      (let ((Op (%create-op
                  Name
                  Loc
                  (list->vector Attrs)
                  (list->vector Operands)
                  (length Regions)
                  (if ResultTypes (list->vector ResultTypes) '())
                  #()))
            (ArgTypesList (map (lambda (R) (if R (car R) '())) Regions)))
        (init-regions
          Op
          (map (lambda (Ts) (map (lambda (T) Loc) Ts)) ArgTypesList)
          ArgTypesList
          (map (lambda (R) (and R (cadr R))) Regions))
        Op))

    ;; Create new builder context for inserting module level operations.
    (define (with-module-builder ModuleOp Thunk)
      (with-builder
        (lambda ()
          (at-block-end (entry-block ModuleOp))
          (Thunk))))

    (define (set-pass-debug-mode V)
      (set! %is-pass-debug-mode
        (not (not V))))
    ));

