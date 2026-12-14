#pragma once

template<class T>
struct ScopedValue {
    T& current;
    T previous;
    ScopedValue(T& current, auto value) : current(current), previous(current) { current = value; }
    ~ScopedValue() { current = previous; }
};
