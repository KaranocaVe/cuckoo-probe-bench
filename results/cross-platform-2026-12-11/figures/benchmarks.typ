#import "@local/liquidglass:0.1.0": glass-canvas, liquid-glass, presets

// 2026-12-11 lab deck palette. Inter is the portable SF Pro Display substitute.
#let ink = rgb("171b22")
#let muted = rgb("5f6976")
#let rule = rgb("dde3eb")
#let gridline = rgb("e8edf2")
#let blue = rgb("0066cc")
#let teal = rgb("008c80")
#let red = rgb("d75b57")
#let red-text = rgb("b5413d")
#let gray = rgb("858e99")

#set page(width: 800pt, height: 370pt, margin: 0pt, fill: white)
#set text(font: "Inter", size: 12pt, fill: ink)
#show: glass-canvas(background: white, ppi: 144)

#let systems = (
  ("apple-m5", "Apple M5"),
  ("taishan-v110", "TaiShan-v110"),
  ("ryzen-5600h", "Ryzen 5 5600H"),
  ("xeon-gold-5218", "Xeon Gold 5218"),
  ("xeon-silver-4316", "Xeon Silver 4316"),
  ("xeon-platinum-8358", "Xeon Platinum 8358"),
  ("xeon-platinum-8370c", "Xeon Platinum 8370C"),
)
#let data = csv("../medians.csv", row-type: dictionary)
#let cases = (
  small: data.filter(r => r.kib == "32" and r.mode == "batch" and r.hits == "50"),
  large: data.filter(r => r.kib == "262144" and r.mode == "batch" and r.hits == "50"),
  chain: data.filter(r => r.kib == "262144" and r.mode == "dependent" and r.hits == "100"),
)

#let observations(case, column, slug) = {
  let values = cases.at(case).filter(row => row.slug == slug)
    .map(row => float(row.at(column))).sorted()
  assert(values.len() == 2, message: "Expected two seed medians for " + slug)
  values
}
#let midpoint(pair) = (pair.first() + pair.last()) / 2
#let decimal(value) = {
  let scaled = int(calc.round(value * 100))
  let fraction = calc.rem(scaled, 100)
  str(calc.quo(scaled, 100)) + "." + (if fraction < 10 { "0" } else { "" }) + str(fraction)
}
#let ratio-range(pair) = {
  let low = decimal(pair.first())
  let high = decimal(pair.last())
  if low == high { low + "×" } else { low + "–" + high + "×" }
}

#let at(x, y, body) = place(top + left, dx: x, dy: y, body)
#let label(x, y, body, size: 12pt, fill: ink, weight: "regular") = at(x, y,
  text(size: size, fill: fill, weight: weight, top-edge: "bounds", bottom-edge: "bounds", body))
#let centered(x, y, body, size: 10pt, fill: muted) = label(x - 25pt, y,
  box(width: 50pt, align(center, body)), size: size, fill: fill)
#let line-between(x1, y1, x2, y2, stroke) = at(x1, y1,
  line(end: (x2 - x1, y2 - y1), stroke: stroke))
#let dot(x, y, color, radius: 3.6pt) = at(x - radius, y - radius,
  circle(radius: radius, fill: color, stroke: none))

#let left-margin = 32pt
#let right-margin = 768pt
#let plot-top = 150pt
#let plot-bottom = 309pt
#let row-y(i) = 163pt + i * 22pt

#let header(title, subtitle, workload, tint) = {
  at(left-margin, 24pt, text(30pt, weight: "bold", tracking: -1.05pt,
    top-edge: "bounds", bottom-edge: "bounds", title))
  label(left-margin, 69pt, subtitle, size: 12pt, fill: muted)
  place(top + right, dx: -32pt, dy: 26pt, liquid-glass(
    width: 152pt, height: 26pt, inset: 0pt, radius: 100%,
    preset: presets.control, tint: tint, shadow-factor: 7%, shadow-expand: 5.0,
    shadow-offset: (0pt, 2pt),
  )[#align(center + horizon, text(10pt, weight: "semibold", workload))])
  line-between(left-margin, 99pt, right-margin, 99pt, 0.75pt + rule)
}
#let footer(body) = label(left-margin, 348pt, body, size: 9.5pt, fill: muted)
#let platform-labels() = {
  for (i, (_, name)) in systems.enumerate() {
    label(left-margin, row-y(i) - 4.5pt, name, size: 11.5pt, weight: "medium")
  }
}
#let scale(left, right, low, high) = value => left + (right - left) * (value - low) / (high - low)

#let axis(x, ticks, unit, reference: none, start: none) = {
  for tick in ticks {
    let px = x(tick)
    let stroke = if tick == reference {
      (paint: gray, thickness: 0.75pt, dash: "dashed")
    } else {
      0.55pt + gridline
    }
    line-between(px, plot-top, px, plot-bottom, stroke)
    centered(px, 319pt, str(tick) + unit, fill: if tick == reference { ink } else { muted })
  }
  let baseline-start = if start == none { ticks.first() } else { start }
  line-between(x(baseline-start), plot-bottom, x(ticks.last()), plot-bottom, 0.65pt + rule)
}

#let interval(pair, y, x, color) = {
  line-between(x(pair.first()), y, x(pair.last()), y,
    (paint: color, thickness: 2pt, cap: "round"))
  dot(x(midpoint(pair)), y, color)
}

#header(
  [SIMD’s edge narrows with prefetch],
  [Batch throughput relative to unrolled scalar · 1× is parity],
  [Batch · 50% hits], rgb("e4effb99"),
)
#platform-labels()

#for (start, condition, detail, workload, metric, color) in (
  (181pt, "32 KiB", "No prefetch", "small", "simd_speedup", blue),
  (381pt, "256 MiB", "No prefetch", "large", "simd_speedup", gray),
  (581pt, "256 MiB", "Both use prefetch", "large", "simd_speedup_prefetch", teal),
) {
  let x = scale(start, start + 173pt, 0.8, 3)
  let pairs = systems.map(((slug, _)) => observations(workload, metric, slug))
  let values = pairs.flatten().sorted()
  label(start, 114pt, condition, weight: "semibold")
  label(start, 132pt, detail, size: 10.5pt, fill: muted)
  label(start + 90pt, 114pt, box(width: 83pt, align(right,
    ratio-range((values.first(), values.last())))), fill: color, weight: "semibold")
  axis(x, (1, 1.5, 2, 2.5, 3), "×", reference: 1, start: 0.8)
  for (i, pair) in pairs.enumerate() {
    interval(pair, row-y(i), x, color)
  }
}
#footer([Dots average the two seed-specific ratios. Lines span both ratios. Prefetch lookahead is 32 queries.])

#pagebreak()

#header(
  [Prefetch speeds up scalar more than SIMD],
  [Throughput with software prefetch relative to the same kernel without it],
  [256 MiB · 50% hits], rgb("e3f3ef99"),
)
#platform-labels()
#dot(190pt, 124pt, teal)
#label(200pt, 119.5pt, [Unrolled scalar], weight: "medium")
#dot(315pt, 124pt, blue)
#label(325pt, 119.5pt, [SIMD], weight: "medium")

#let prefetch-x = scale(187pt, 744pt, 0, 4)
#axis(prefetch-x, (0, 1, 2, 3, 4), "×", reference: 1)
#for (i, (slug, _)) in systems.enumerate() {
  for (offset, metric, color) in (
    (-4.5pt, "scalar_prefetch_speedup", teal),
    (4.5pt, "simd_prefetch_speedup", blue),
  ) {
    let y = row-y(i) + offset
    let value = midpoint(observations("large", metric, slug))
    let end = prefetch-x(value)
    at(prefetch-x(0), y - 3pt, rect(width: end - prefetch-x(0), height: 6pt,
      radius: 1.5pt, fill: color, stroke: none))
    label(end + 6pt, y - 3.8pt, decimal(value) + "×",
      size: 10pt, fill: color, weight: "semibold")
  }
}
#footer([Bars average the two seed-specific ratios. Both kernels use a lookahead of 32 queries.])

#pagebreak()

#header(
  [Address dependence raises lookup latency],
  [Dependent lookup time in ns · Both scalar kernels read the same two buckets],
  [256 MiB · 100% hits], rgb("fdecec99"),
)
#platform-labels()
#dot(190pt, 124pt, teal)
#label(200pt, 119.5pt, [Independent addresses], weight: "medium")
#dot(366pt, 124pt, red)
#label(376pt, 119.5pt, [Second address waits], weight: "medium")
#label(650pt, 119.5pt, [Serial / independent], weight: "semibold")

#let latency-x = scale(187pt, 625pt, 80, 300)
#axis(latency-x, (80, 120, 160, 200, 240, 280, 300), "")
#for (i, (slug, _)) in systems.enumerate() {
  let y = row-y(i)
  let independent = observations("chain", "parallel2", slug)
  let serial = observations("chain", "serial2", slug)
  let x1 = latency-x(midpoint(independent))
  let x2 = latency-x(midpoint(serial))
  line-between(x1 + 4.5pt, y, x2 - 4.5pt, y, 1.3pt + rgb("bac5d1"))
  interval(independent, y, latency-x, teal)
  interval(serial, y, latency-x, red)
  label(650pt, y - 4.5pt, ratio-range(observations("chain", "serial_penalty", slug)),
    size: 11.5pt, fill: red-text, weight: "semibold")
}
#footer([Dots average the two seed medians. Colored lines span both medians. Each seed has nine timed rounds.])
