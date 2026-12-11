args <- commandArgs(trailingOnly = TRUE)
root <- if (length(args)) args[[1]] else "."
data <- read.csv(file.path(root, "medians.csv"))
systems <- rev(c("apple-m5", "taishan-v110", "ryzen-5600h", "xeon-gold-5218",
                 "xeon-silver-4316", "xeon-platinum-8358", "xeon-platinum-8370c"))
labels <- rev(c("Apple M5", "TaiShan-v110", "Ryzen 5 5600H", "Xeon Gold 5218",
                "Xeon Silver 4316", "Xeon Platinum 8358", "Xeon Platinum 8370C"))
panels <- list(
    list(kib=32, mode="batch", hits=50, column="simd_speedup", limits=c(0.9, 2.75),
         title="32 KiB batch", ratio="Unrolled scalar / SIMD", color="#136e80"),
    list(kib=262144, mode="batch", hits=50, column="simd_speedup_prefetch", limits=c(0.9, 1.25),
         title="256 MiB batch + prefetch", ratio="Unrolled scalar / SIMD", color="#136e80"),
    list(kib=262144, mode="dependent", hits=100, column="serial_penalty", limits=c(0.9, 1.9),
         title="256 MiB dependent", ratio="Serial addresses / independent", color="#a84d21")
)

png(file.path(root, "speedups.png"), width=1830, height=810, res=160, bg="white")
par(mfrow=c(1, 3), oma=c(3.6, 0, 3.4, 0), family="sans", las=1)
for (i in seq_along(panels)) {
    panel <- panels[[i]]
    slice <- subset(data, kib == panel$kib & mode == panel$mode & hits == panel$hits)
    groups <- lapply(systems, function(system) slice[slice$slug == system, panel$column])
    spans <- t(vapply(groups, range, c(0, 0)))
    midpoints <- vapply(groups, median, 0)
    y <- seq_along(systems)
    par(mar=c(3.5, if (i == 1) 11.5 else 1.1, 3, 1.8))
    plot(midpoints, y, xlim=panel$limits, ylim=c(0.6, 7.55), type="n", axes=FALSE,
         xlab="", ylab="", xaxs="i", yaxs="i")
    abline(h=y, col="#e7ebef")
    abline(v=1, col="#6c7782", lty=2)
    ticks <- sort(unique(c(1, pretty(panel$limits, n=4))))
    ticks <- ticks[ticks >= panel$limits[1] & ticks <= panel$limits[2]]
    axis(1, at=ticks, labels=paste0(ticks, "x"), col="#6c7782", col.axis="#334257")
    if (i == 1) axis(2, at=y, labels=labels, tick=FALSE, cex.axis=0.84, col.axis="#182534")
    segments(spans[,1], y, spans[,2], y, col=panel$color, lwd=2.8)
    points(midpoints, y, pch=19, cex=0.87, col=panel$color)
    title(main=panel$title, cex.main=1, col.main="#182534", adj=0)
    mtext(panel$ratio, side=1, line=2.35, cex=0.75, col="#334257")
}
mtext("Cuckoo lookup ablations on seven CPUs", side=3, outer=TRUE, line=1.35, cex=1.25,
      font=2, col="#182534")
mtext("Each line spans two seed-specific ratios of 9-round medians. Batch: 50% hits. Dependent: 100% hits.",
      side=1, outer=TRUE, line=1.35, cex=0.78, col="#334257")
invisible(dev.off())
