// Turn any picture into the home screen background the stock UI loads: a 1920x1080 JPEG
// (background_disconnect.jpg in extern_bitmap), filled or fitted, on black.

export const SCREEN_W = 1920;
export const SCREEN_H = 1080;

function loadImage(file: File): Promise<HTMLImageElement> {
  return new Promise((resolve, reject) => {
    const img = new Image();
    const url = URL.createObjectURL(file);
    img.onload = () => { URL.revokeObjectURL(url); resolve(img); };
    img.onerror = () => { URL.revokeObjectURL(url); reject(new Error("cannot load image")); };
    img.src = url;
  });
}

function drawFitted(
  ctx: CanvasRenderingContext2D,
  img: HTMLImageElement,
  fit: "cover" | "contain",
): void {
  const scale =
    fit === "cover"
      ? Math.max(SCREEN_W / img.width, SCREEN_H / img.height)
      : Math.min(SCREEN_W / img.width, SCREEN_H / img.height);
  const w = img.width * scale;
  const h = img.height * scale;
  ctx.drawImage(img, (SCREEN_W - w) / 2, (SCREEN_H - h) / 2, w, h);
}

/// Convert a photo File to a 1920x1080 JPEG — the format the stock goggles UI
/// loads from extern_bitmap (background_disconnect.jpg).
export async function toScreenJpeg(
  file: File,
  fit: "cover" | "contain" = "cover",
  quality = 0.92,
): Promise<Uint8Array<ArrayBuffer>> {
  const img = await loadImage(file);
  const canvas = document.createElement("canvas");
  canvas.width = SCREEN_W;
  canvas.height = SCREEN_H;
  const ctx = canvas.getContext("2d");
  if (!ctx) throw new Error("no canvas 2d context");
  ctx.fillStyle = "#000";
  ctx.fillRect(0, 0, SCREEN_W, SCREEN_H);
  drawFitted(ctx, img, fit);
  const blob: Blob = await new Promise((res, rej) =>
    canvas.toBlob((b) => (b ? res(b) : rej(new Error("JPEG encode failed"))), "image/jpeg", quality),
  );
  return new Uint8Array(await blob.arrayBuffer()) as Uint8Array<ArrayBuffer>;
}
