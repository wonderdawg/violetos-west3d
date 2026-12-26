/* Box-filtered coverage of a band |d| < r: right for hairlines as well. */
float band(float d, float r) { return clamp(r - d + 0.5, 0.0, 1.0) - clamp(-r - d + 0.5, 0.0, 1.0); }
