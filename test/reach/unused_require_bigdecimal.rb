# Requiring bigdecimal without naming BigDecimal or BigMath compiles none of
# BigDecimal's methods: pure self-constructing constants (NAN, INFINITY) stay
# deferred while no instance of BigDecimal can exist, so BigDecimal#initialize,
# arithmetic, parsing, and formatting are all pruned.
# absent: sp_BigDecimal_new sp_BigDecimal_initialize sp_BigDecimal__plus sp_BigDecimal_s___divmod_mag sp_BigDecimal_to_s
require "bigdecimal"
puts "x"
