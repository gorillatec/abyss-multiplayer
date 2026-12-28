"""Original poses for a shared human rig. Generate local tracks with the SDK's reference pose."""
import gzip
import json
import math
import sqlite3
import sys
from pathlib import Path

import numpy as np


FPS = 24
# One extra key closes each clip on its starting stance.
DURATION = dict(Wave=54, Yes=36, Dance=96, Cheer=51, No=42, Laugh=54, Bow=51, Shrug=48)
RAD = math.pi / 180


def rotation(axis, degrees):
    a, b = (axis + 1) % 3, (axis + 2) % 3
    mat = np.eye(3)
    mat[a, a] = mat[b, b] = math.cos(degrees * RAD)
    mat[b, a] = math.sin(degrees * RAD)
    mat[a, b] = -mat[b, a]
    return mat


def x(angle): return rotation(0, angle)
def y(angle): return rotation(1, angle)
def z(angle): return rotation(2, angle)
def unit(vector): return vector / np.linalg.norm(vector)


def matrix(q):
    i, j, k, w = unit(q)
    return np.array([[1-2*(j*j+k*k), 2*(i*j-k*w), 2*(i*k+j*w)],
                     [2*(i*j+k*w), 1-2*(i*i+k*k), 2*(j*k-i*w)],
                     [2*(i*k-j*w), 2*(j*k+i*w), 1-2*(i*i+j*j)]])


def quaternion(m):
    # Extract around the largest component, including rotations near 180 degrees.
    q = np.zeros(4)
    i = np.argmax([*m.diagonal(), np.trace(m)])
    if i == 3:
        q[:] = [m[2, 1]-m[1, 2], m[0, 2]-m[2, 0], m[1, 0]-m[0, 1], 1+np.trace(m)]
    else:
        j, k = (i+1) % 3, (i+2) % 3
        q[i] = 1 + m[i, i] - m[j, j] - m[k, k]
        q[j], q[k], q[3] = m[i, j]+m[j, i], m[i, k]+m[k, i], m[k, j]-m[j, k]
    return unit(q)


def skeleton(sdk):
    path = sdk / 'Documentation/RecoveredProperties/Properties.sqlite'
    with sqlite3.connect(path.resolve().as_uri() + '?mode=ro&immutable=1', uri=True) as db:
        row, = db.execute("SELECT decoded_json_gzip FROM package_data d JOIN packages p ON p.id=d.package_id "
                          "WHERE p.path='/Game/MadeInAbyss/Characters/SKEL_Human'").fetchone()
        source = next(o for o in json.loads(gzip.decompress(row)) if o['Type'] == 'Skeleton')['ReferenceSkeleton']
    info = source['FinalRefBoneInfo']
    joints = {}
    for entry, pose in zip(info, source['FinalRefBonePose']):
        parent = entry['ParentIndex']
        pos = np.array([pose['Translation'][k] for k in 'XYZ'])
        rot = matrix(np.array([pose['Rotation'][k] for k in 'XYZW']))
        world = joints[info[parent]['Name']][3] @ rot if parent >= 0 else rot
        joints[entry['Name']] = (info[parent]['Name'] if parent >= 0 else None, pos, rot, world)
    return joints


def ease(t):
    t = min(max(t, 0.), 1.)
    return t*t*(3-2*t)


def envelope(t, start, up, down, end):
    return ease((t-start)/(up-start)) * ease((end-t)/(end-down))


def keys(t, *points):
    for (ta, a), (tb, b) in zip(points, points[1:]):
        if t < tb:
            return a + (b-a) * ease((t-ta)/(tb-ta))
    return points[-1][1]


# Angles in the character's own frame. X left, Y forward, Z up.
# Shoulder elevation, forward reach, elbow plane, elbow bend, wrist sway, palm roll, finger curl.
RELAX = np.array([-54., 16., -23., 16., -8., 0., 14.])


def gesture(name, t):
    arms = [RELAX.copy(), RELAX.copy()]
    lift = [0., 0.]
    feet = [0., 0.]
    lean = pitch = turn = nod = glance = tilt = sway = crouch = forward = 0.
    show = envelope(t, 0, .28, .7, 1.)
    beat = 2*math.pi*t
    if name == 'Wave':
        up = envelope(t, .02, .25, .77, .99)
        sweep = math.sin(beat*3.75 - .35) * envelope(t, .19, .3, .73, .84)
        arms[1] += up*(np.array([-14, 14, 70, 94, 0, 0, 2])-RELAX)
        arms[1][3] += 10*sweep
        arms[1][4] += 13*sweep + 6*math.cos(beat*3.75)*up
        lean, tilt, sway, lift[1] = 3*up, 8*up, 1.5*show, 9*up
        turn, glance = 7*show, -8*show
        crouch = 1.2*envelope(t, 0, .08, .10, .22)
    elif name == 'Yes':
        nod = keys(t, (0, 0), (.14, -7), (.30, 24), (.44, -6), (.64, 21), (.85, -4), (1, 0))
        pitch, crouch = nod*.23, max(nod, 0)*.066
        for arm in arms:
            arm[3] += crouch*4
    elif name == 'No':
        glance = keys(t, (0, 0), (.18, -28), (.39, 31), (.59, -29), (.78, 24), (1, 0))
        turn, tilt, nod = glance*.22, -glance*.13, 3*show
        sway = -.036*glance
        for arm in arms:
            arm[0] += 7*show
    elif name == 'Dance':
        # Four grounded side steps with delayed shoulders and alternating disco points.
        weight = envelope(t, 0, .11, .86, 1.)
        side = math.sin(2*beat-.65)*weight
        bounce = .5+.5*math.sin(4*beat-.45)
        sway, crouch = 4*side, (1.8+3.1*bounce)*weight
        lean, turn = -10*side, 13*math.sin(2*beat+.45)*weight
        glance, tilt, nod, pitch = -.65*turn, 4*side, (8*bounce-4)*weight, 5*weight
        for i, sign in enumerate((1, -1)):
            tap = max(0, -side*sign)**2
            feet[i] = 4*tap
            lift[i] = 2*tap
            high = .5 + .5*sign*math.sin(2*beat-.36)
            point = np.array([-42+59*high, 25, 18+44*high, 76-31*high, 9*side, 8, 39])
            arms[i] += weight*(point-RELAX)
    elif name == 'Cheer':
        rise = envelope(t, .10, .31, .74, .96)
        windup = envelope(t, 0, .11, .14, .26)
        pump = envelope(t, .39, .48, .50, .61)
        crouch = 4.3*windup+2.3*pump+1.7*envelope(t, .74, .85, .88, 1.)
        nod, pitch, forward = -6*rise+6*pump, 11*windup-2*rise, -1.4*windup
        for i, arm in enumerate(arms):
            arm += rise*(np.array([9, 27, 61, 58, 2, 0, 48])-RELAX)
            arm[0] -= 21*pump
            arm[3] += 53*windup+37*pump
            lift[i] = 2*rise-3*pump
    elif name == 'Laugh':
        pulse = (1+math.sin(beat*4))*.5*show
        arms[0] += show*(np.array([-68, 31, -42, 87, 6, -4, 16])-RELAX)
        arms[1] += show*(np.array([-54, 52, 20, 86, 0, 14, 22])-RELAX)
        lift = [4*show+7*pulse, 6*show+6*pulse]
        crouch, pitch, nod = .7*show+1.1*pulse, 6*show+6*pulse, -10*show+10*pulse
        tilt, turn = -7*show, 5*show
    elif name == 'Bow':
        bow = envelope(t, .04, .4, .56, .95)
        pitch, nod, crouch, forward = 42*bow, 15*bow, 2.3*bow, -4.5*bow
        for arm in arms:
            arm += bow*(np.array([-58, 14, 0, 8, 0, 0, 2])-RELAX)
    elif name == 'Shrug':
        shrug = envelope(t, .02, .32, .66, 1.)
        shoulders = envelope(t, .08, .27, .58, .91)
        tilt, glance = 13*shrug, -8*shrug
        for i, arm in enumerate(arms):
            lift[i] = 19*shoulders
            arm += shrug*(np.array([-62, 23, 67, 80, 0, 76, 7])-RELAX)
    return (sway, forward, crouch), (lean, pitch, turn), (nod, glance, tilt), arms, lift, feet



def arm_frame(side, elevation, forward, plane):
    a, f, p = np.radians((elevation, forward, plane))
    away = np.array([side*math.cos(a), 0., math.sin(a)])
    up = np.array([-side*math.sin(a), 0., math.cos(a)])
    front = np.array([0., 1., 0.])
    u = away*math.cos(f)+front*math.sin(f)
    v = (front*math.cos(f)-away*math.sin(f))*math.cos(p)+up*math.sin(p)
    return np.column_stack((u, v, np.cross(u, v)))


def pose(rig, name, t):
    travel, chest, head, arms, lift, feet = gesture(name, t)
    offset, forward, crouch = travel
    lean, pitch, turn = chest
    nod, glance, tilt = head
    rotations, positions, tracks = {}, {}, {}

    def joint(key, target=None, delta=None, at=None):
        parent, pos, ref, _ = rig[key]
        parent_basis = rotations[parent] if parent else np.eye(3)
        if at is not None:
            pos = np.array(at)
        local = parent_basis.T @ target if target is not None else ref if delta is None else ref @ delta
        rotations[key] = parent_basis @ local
        positions[key] = positions[parent] + parent_basis @ pos if parent else pos
        tracks[key] = np.r_[pos, quaternion(local)]

    joint('@00')
    joint('base', at=(offset, forward, 53.1-crouch))
    joint('base-Pelvis')
    for i, portion in enumerate((.32, .67, 1.)):
        key = 'base-Spine'+(str(i) if i else '')
        upper = z(turn*portion) @ y(lean*portion) @ x(-pitch*portion)
        joint(key, upper @ rig[key][3])
    for key, portion in [('base-Neck', .4), ('base-Head', 1.)]:
        gaze = z(glance*portion) @ y(tilt*portion) @ x(-(13 if portion < 1 else 5) - nod*portion)
        joint(key, upper @ gaze @ rig[key][3])
    for i, side in enumerate((1, -1)):
        label = 'LR'[i]
        prefix = f'base-{label}-'
        clavicle = prefix+'Clavicle'
        joint(clavicle, upper @ y(-side*lift[i]) @ rig[clavicle][3])
        elevation, reach, plane, bend, flick, twist, curl = arms[i]
        shoulder = z(turn) @ y(lean*.7) @ arm_frame(side, elevation, reach, plane)
        joint(prefix+'UpperArm', shoulder)
        joint(prefix+'Forearm', shoulder @ z(bend))
        joint('elbow_'+label, delta=z(.5*bend))
        joint(prefix+'Hand', shoulder @ z(bend+flick) @ x(side*(90+twist)))
        for part, angle in [(prefix+'ForeTwist', twist), ('base-'+label+'UpArmTwist', plane)]:
            for segment, fraction in enumerate((0 if part.endswith('ForeTwist') else -.7, .33, .33)):
                joint(part+(str(segment) if segment else ''), delta=x(side*angle*fraction))
        for finger in range(1, 5):
            for segment, strength in enumerate((.71, 1., .58)):
                joint(prefix+'Finger'+str(finger)+(str(segment) if segment else ''), delta=z(-strength*curl))

        # Two-bone solve with the ankle planted and a soft forward knee.
        thigh, calf, foot = (prefix+n for n in ('Thigh', 'Calf', 'Foot'))
        hip = positions['base-Pelvis'] + rotations['base-Pelvis'] @ rig[thigh][1]
        ankle = np.array([side*9.1, 0.2 if i == 0 else -3.6, 6.5+feet[i]])
        direction = unit(ankle-hip)
        distance = np.linalg.norm(ankle-hip)
        pole = np.array([side*.16, 1., 0.])
        bend = unit(pole-direction*np.dot(direction, pole))
        upper_leg, lower_leg = np.linalg.norm(rig[calf][1]), np.linalg.norm(rig[foot][1])
        along = (upper_leg**2 - lower_leg**2 + distance**2)/(2*distance)
        knee = hip + along*direction + math.sqrt(max(0., upper_leg**2-along**2))*bend
        normal = np.cross(direction, -bend)
        for key, vector in [(thigh, knee-hip), (calf, ankle-knee)]:
            axis = unit(vector)
            joint(key, np.column_stack((axis, np.cross(normal, axis), normal)))
        joint(foot, z(-side*6) @ rig[foot][3])
        joint('knee_'+label, delta=z(-.5*math.degrees(math.acos(np.clip(
            unit(knee-hip) @ unit(ankle-knee), -1, 1)))))
    return tracks


def samples(rig, name):
    frames = DURATION[name]
    poses = [pose(rig, name, frame/frames) for frame in range(frames+1)]
    for key in poses[0]:
        data = np.array([p[key] for p in poses])
        if key != '@00' and np.allclose(data, data[0]) and np.allclose(matrix(data[0, 3:]), rig[key][2]):
            continue
        for frame in range(1, frames+1):
            if data[frame, 3:] @ data[frame-1, 3:] < 0:
                data[frame, 3:] *= -1
        assert np.isfinite(data).all() and np.allclose(data[0], data[-1])
        yield key, data


def write(rig, out):
    out.mkdir(parents=True, exist_ok=True)
    for name, frames in DURATION.items():
        with (out/f'A_{name}.tsv').open('w', encoding='utf8') as file:
            print(frames+1, file=file)
            for key, data in samples(rig, name):
                print(key, file=file)
                np.savetxt(file, data, fmt='%.9g')


if __name__ == '__main__':
    write(skeleton(Path(sys.argv[1])), Path(sys.argv[2]))
