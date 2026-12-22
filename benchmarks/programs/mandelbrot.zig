const std = @import("std");

fn printInt(io: std.Io, v: i64) void {
    var buf: [64]u8 = undefined;
    const out = std.fmt.bufPrint(&buf, "{d}\n", .{v}) catch return;
    std.Io.File.stdout().writeStreamingAll(io, out) catch return;
}

pub fn main(init: std.process.Init) void {
    var count: i64 = 0;
    var y: i64 = -256;
    while (y < 256) : (y += 1) {
        var x: i64 = -256;
        while (x < 256) : (x += 1) {
            const cr: f64 = @as(f64, @floatFromInt(x)) / 128.0;
            const ci: f64 = @as(f64, @floatFromInt(y)) / 128.0;
            var zr: f64 = 0.0;
            var zi: f64 = 0.0;
            var iter: i64 = 0;
            while (iter < 100) : (iter += 1) {
                const zr2 = zr * zr;
                const zi2 = zi * zi;
                if (zr2 + zi2 > 4.0) break;
                zi = 2.0 * zr * zi + ci;
                zr = zr2 - zi2 + cr;
            }
            if (iter == 100) count += 1;
        }
    }
    printInt(init.io, count);
}
