.text
.p2align 2

.macro tail target
    adrp x16, \target@GOTPAGE
    ldr x16, [x16, \target@GOTPAGEOFF]
    br x16
.endm

.globl "_$s8StoreKit7ProductV16priceFormatStyleSo9NSDecimala10FoundationE0eF0V8CurrencyVvg"
"_$s8StoreKit7ProductV16priceFormatStyleSo9NSDecimala10FoundationE0eF0V8CurrencyVvg":
    mov w0, #0x5355
    movk w0, #0x44, lsl #16
    mov x1, #0xe300000000000000
    adrp x16, "_$s10Foundation20ParseableFormatStylePAASo9NSDecimalaAAE0cD0V8CurrencyVRszrlE8currency4codeAISS_tFZ"@GOTPAGE
    ldr x16, [x16, "_$s10Foundation20ParseableFormatStylePAASo9NSDecimalaAAE0cD0V8CurrencyVRszrlE8currency4codeAISS_tFZ"@GOTPAGEOFF]
    br x16

.globl _objc_claimAutoreleasedReturnValue
_objc_claimAutoreleasedReturnValue:
    tail _objc_retainAutoreleasedReturnValue

.macro retain_reg reg
.globl _objc_retain_x\reg
_objc_retain_x\reg:
    mov x0, x\reg
    tail _objc_retain
.endm

.macro release_reg reg
.globl _objc_release_x\reg
_objc_release_x\reg:
    mov x0, x\reg
    tail _objc_release
.endm

retain_reg 1
retain_reg 2
retain_reg 3
retain_reg 4
retain_reg 5
retain_reg 8
retain_reg 9
retain_reg 19
retain_reg 20
retain_reg 21
retain_reg 22
retain_reg 23
retain_reg 24
retain_reg 25
retain_reg 26

release_reg 1
release_reg 8
release_reg 9
release_reg 19
release_reg 20
release_reg 21
release_reg 22
release_reg 23
release_reg 24
release_reg 25
release_reg 26
release_reg 27
release_reg 28
