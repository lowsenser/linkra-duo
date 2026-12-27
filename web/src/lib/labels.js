/**
 * Start position for a text label next to a marker, or null if it would overlap the previous one.
 * Near the right edge the label moves left, so the drawn boxes are compared, not the markers.
 * @param x marker position, @param width text width, @param right last usable pixel
 * @param prevEnd right end of the previous label in the same row (undefined = none)
 */
export function labelStart(x, width, right, prevEnd, gap = 8) {
  const start = Math.min(x + 6, right - width)
  return prevEnd != null && start < prevEnd + gap ? null : start
}
