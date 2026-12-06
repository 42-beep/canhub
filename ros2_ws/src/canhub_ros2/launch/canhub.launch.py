from launch import LaunchDescription
from launch.actions import DeclareLaunchArgument
from launch.substitutions import LaunchConfiguration
from launch_ros.actions import Node
from launch_ros.parameter_descriptions import ParameterValue


def generate_launch_description():
    iface = LaunchConfiguration('interface')
    use_ringbuf = LaunchConfiguration('use_ringbuf')

    return LaunchDescription([
        DeclareLaunchArgument('interface', default_value='vcan0',
                              description='要监听的 SocketCAN 网卡名'),
        DeclareLaunchArgument('use_ringbuf', default_value='true',
                              description='true 走 ringbuf 解耦，false 直接发布'),
        DeclareLaunchArgument('bus_id', default_value='0',
                              description='多卡采集时给每条总线编号'),
        Node(
            package='canhub_ros2',
            executable='canhub_node',
            name='canhub_node',
            output='screen',
            parameters=[{
                'interface': iface,
                'use_ringbuf': ParameterValue(use_ringbuf, value_type=bool),
                'bus_id': ParameterValue(LaunchConfiguration('bus_id'), value_type=int),
            }],
        ),
    ])
