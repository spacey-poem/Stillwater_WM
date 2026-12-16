//! Dwindle tiling, as layout/dwindle.hpp: a binary tree per workspace. A new
//! window splits the focused tile; each split goes across the longer side of
//! its box, so tiles spiral inward.

use smithay::utils::{Logical, Rectangle};

pub type WinId = u64;

#[derive(Debug, Clone)]
pub enum Node {
    Leaf(WinId),
    Split { ratio: f32, a: Box<Node>, b: Box<Node> },
}

impl Node {
    fn contains(&self, id: WinId) -> bool {
        match self {
            Node::Leaf(w) => *w == id,
            Node::Split { a, b, .. } => a.contains(id) || b.contains(id),
        }
    }

    fn last_leaf(&self) -> WinId {
        match self {
            Node::Leaf(w) => *w,
            Node::Split { b, .. } => b.last_leaf(),
        }
    }

    /// Replaces the leaf `at` with a split holding it and `id`.
    fn insert_at(&mut self, at: WinId, id: WinId) -> bool {
        match self {
            Node::Leaf(w) if *w == at => {
                *self = Node::Split { ratio: 0.5, a: Box::new(Node::Leaf(at)), b: Box::new(Node::Leaf(id)) };
                true
            }
            Node::Leaf(_) => false,
            Node::Split { a, b, .. } => a.insert_at(at, id) || b.insert_at(at, id),
        }
    }

    /// Removes `id`; returns the node that should replace self (None = empty).
    fn remove(self, id: WinId) -> Option<Node> {
        match self {
            Node::Leaf(w) if w == id => None,
            leaf @ Node::Leaf(_) => Some(leaf),
            Node::Split { ratio, a, b } => {
                let a = a.remove(id);
                let b = b.remove(id);
                match (a, b) {
                    (Some(a), Some(b)) => Some(Node::Split { ratio, a: Box::new(a), b: Box::new(b) }),
                    (Some(n), None) | (None, Some(n)) => Some(n),
                    (None, None) => None,
                }
            }
        }
    }

    fn swap(&mut self, x: WinId, y: WinId) {
        match self {
            Node::Leaf(w) => {
                if *w == x {
                    *w = y;
                } else if *w == y {
                    *w = x;
                }
            }
            Node::Split { a, b, .. } => {
                a.swap(x, y);
                b.swap(x, y);
            }
        }
    }

    fn layout(&self, r: Rectangle<i32, Logical>, gap: i32, out: &mut Vec<(WinId, Rectangle<i32, Logical>)>) {
        match self {
            Node::Leaf(w) => out.push((*w, r)),
            Node::Split { ratio, a, b } => {
                let (ra, rb) = if r.size.w >= r.size.h {
                    let wa = (((r.size.w - gap) as f32) * ratio).round() as i32;
                    (
                        Rectangle::new(r.loc, (wa, r.size.h).into()),
                        Rectangle::new((r.loc.x + wa + gap, r.loc.y).into(), (r.size.w - wa - gap, r.size.h).into()),
                    )
                } else {
                    let ha = (((r.size.h - gap) as f32) * ratio).round() as i32;
                    (
                        Rectangle::new(r.loc, (r.size.w, ha).into()),
                        Rectangle::new((r.loc.x, r.loc.y + ha + gap).into(), (r.size.w, r.size.h - ha - gap).into()),
                    )
                };
                a.layout(ra, gap, out);
                b.layout(rb, gap, out);
            }
        }
    }

    /// Adjusts the ratio of the innermost split holding `id` whose direction
    /// matches `horizontal`.
    fn resize(&mut self, id: WinId, delta: f32, horizontal: bool, r: Rectangle<i32, Logical>) -> bool {
        match self {
            Node::Leaf(_) => false,
            Node::Split { ratio, a, b } => {
                let split_h = r.size.w >= r.size.h;
                let (ra, rb) = if split_h {
                    let wa = (r.size.w as f32 * *ratio) as i32;
                    (
                        Rectangle::new(r.loc, (wa, r.size.h).into()),
                        Rectangle::new((r.loc.x + wa, r.loc.y).into(), (r.size.w - wa, r.size.h).into()),
                    )
                } else {
                    let ha = (r.size.h as f32 * *ratio) as i32;
                    (
                        Rectangle::new(r.loc, (r.size.w, ha).into()),
                        Rectangle::new((r.loc.x, r.loc.y + ha).into(), (r.size.w, r.size.h - ha).into()),
                    )
                };
                let in_a = a.contains(id);
                let in_b = b.contains(id);
                if in_a && a.resize(id, delta, horizontal, ra) {
                    return true;
                }
                if in_b && b.resize(id, delta, horizontal, rb) {
                    return true;
                }
                if (in_a || in_b) && split_h == horizontal {
                    *ratio = (*ratio + delta).clamp(0.15, 0.85);
                    return true;
                }
                false
            }
        }
    }
}

#[derive(Debug, Clone, Default)]
pub struct Dwindle {
    root: Option<Node>,
}

impl Dwindle {
    pub fn contains(&self, id: WinId) -> bool {
        self.root.as_ref().is_some_and(|r| r.contains(id))
    }

    /// Splits `next_to`'s tile (or the last one) to make room for `id`.
    pub fn insert(&mut self, id: WinId, next_to: Option<WinId>) {
        if self.contains(id) {
            return;
        }
        match &mut self.root {
            None => self.root = Some(Node::Leaf(id)),
            Some(root) => {
                let at = next_to.filter(|w| root.contains(*w)).unwrap_or_else(|| root.last_leaf());
                root.insert_at(at, id);
            }
        }
    }

    pub fn remove(&mut self, id: WinId) {
        if let Some(root) = self.root.take() {
            self.root = root.remove(id);
        }
    }

    pub fn swap(&mut self, x: WinId, y: WinId) {
        if let Some(root) = &mut self.root {
            if root.contains(x) && root.contains(y) {
                root.swap(x, y);
            }
        }
    }

    pub fn resize(&mut self, id: WinId, delta: f32, horizontal: bool, area: Rectangle<i32, Logical>) {
        if let Some(root) = &mut self.root {
            root.resize(id, delta, horizontal, area);
        }
    }

    pub fn layout(&self, area: Rectangle<i32, Logical>, gap: i32) -> Vec<(WinId, Rectangle<i32, Logical>)> {
        let mut out = Vec::new();
        if let Some(root) = &self.root {
            root.layout(area, gap, &mut out);
        }
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn spiral_and_remove() {
        let mut d = Dwindle::default();
        let area = Rectangle::new((0, 0).into(), (1000, 600).into());
        d.insert(1, None);
        assert_eq!(d.layout(area, 10), vec![(1, area)]);
        d.insert(2, Some(1));
        let l = d.layout(area, 10);
        assert_eq!(l[0].1.size.w, 495);
        assert_eq!(l[1].1.loc.x, 505);
        d.insert(3, Some(2));
        let l = d.layout(area, 10);
        assert_eq!(l.len(), 3);
        // window 2's tile split vertically (it is taller than wide)
        assert_eq!(l[1].1.size.h, 295);
        d.remove(2);
        let l = d.layout(area, 10);
        assert_eq!(l.len(), 2);
        assert_eq!(l[1].0, 3);
        d.remove(1);
        d.remove(3);
        assert!(d.layout(area, 10).is_empty());
    }
}
