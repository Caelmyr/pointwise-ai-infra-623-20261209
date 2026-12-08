import unittest
from array import array
from capture import CaptureSession


class NormalTests(unittest.TestCase):
    def test_stride_threshold_and_snapshot(self):
        src = array('i', [-5, 3, 99, 2, -2147483648, 99])
        session = CaptureSession(30)
        result = session.submit(src, 2, 2, 3, [(0,0,2,1,3), (0,1,1,1,3),
                                               (1,1,1,1,2147483647)])
        self.assertEqual([x[:2] for x in result], [(1,'held'),(0,'clear'),(1,'held')])
        a, b = result[0][2], result[2][2]
        src[:] = array('i', [0]*6)
        self.assertEqual(session.read(a), (-5,2))
        self.assertEqual(session.read(b), (-2147483648,))
        session.release(a)
        session.release(b)
        self.assertEqual(session.retained, 0)
        with self.assertRaises(KeyError): session.read(a)

    def test_capacity_and_validation(self):
        src = array('i', [7]*8)
        session = CaptureSession(3)
        self.assertEqual(session.submit(src, 2, 4, 4, [(0,0,2,2,3)]), [(4,'busy',None)])
        self.assertEqual(session.submit(src, 2, 4, 4, []), [])
        with self.assertRaises(ValueError):
            session.submit(src, 2,4,4, [(0,0,1,1,0),(0,3,1,2,3)])
        self.assertEqual(session.retained, 0)
        _,_,ticket = session.submit(src, 2,4,4, [(0,0,1,3,0)])[0]
        self.assertEqual(session.read(ticket), (7,7,7))
        session.release(ticket)
        self.assertEqual(session.retained, 0)

if __name__ == '__main__':
    unittest.main()
