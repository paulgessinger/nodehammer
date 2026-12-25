// Both the camera pass and the light pass must discard exactly the same sector.
bool insideWedge(vec2 p, vec2 start, vec2 finish, bool large_cut) {
    float a = start.x * p.y - start.y * p.x;
    float b = finish.x * p.y - finish.y * p.x;
    return large_cut ? (a >= 0.0 || b <= 0.0) : (a >= 0.0 && b <= 0.0);
}
